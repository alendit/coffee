//! The display driver applies a detached request without holding the
//! data-plane lock. Only its matching token can release the touch pause.
#![forbid(unsafe_code)]
include!(concat!(env!("OUT_DIR"), "/display_geometry.rs"));

#[repr(C)]
#[derive(Clone, Copy, PartialEq, Eq)]
pub(super) struct Geometry {
    pub(super) rotation: u8,
    pub(super) width: u16,
    pub(super) height: u16,
    pub(super) generation: u32,
}

#[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
pub(super) const PIXEL_BYTES: usize = LANDSCAPE_WIDTH as usize * LANDSCAPE_HEIGHT as usize * 3;
#[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
const _: () = {
    assert!(PIXEL_BYTES == 230_400);
    assert!(PIXEL_BYTES == PORTRAIT_WIDTH as usize * PORTRAIT_HEIGHT as usize * 3);
};

impl Geometry {
    #[cfg(any(target_arch = "xtensa", feature = "screen-host"))]
    pub(super) fn valid(self) -> bool {
        self.rotation < ROTATION_COUNT && self == Self::new(self.rotation, self.generation)
    }

    pub(super) const fn new(rotation: u8, generation: u32) -> Self {
        let landscape = rotation & 1 != 0;
        Self {
            rotation,
            width: if landscape {
                LANDSCAPE_WIDTH
            } else {
                PORTRAIT_WIDTH
            },
            height: if landscape {
                LANDSCAPE_HEIGHT
            } else {
                PORTRAIT_HEIGHT
            },
            generation,
        }
    }
}

#[repr(C)]
#[derive(Clone, Copy, PartialEq, Eq)]
pub(super) struct Token {
    pub(super) generation: u32,
    pub(super) rotation: u8,
}

#[derive(Clone, Copy)]
#[repr(C)]
pub(super) struct View {
    pub(super) geometry: Geometry,
    pub(super) requested: Token,
    error: u8,
    pending: bool,
    paused: bool,
}

const _: () = assert!(size_of::<View>() == 24 && size_of::<Token>() == 8);

pub(super) struct Rotation {
    view: View,
    applying: Option<Token>,
    initialized: bool,
}

/// Only an accepted transition with no newer pending rotation may
/// release the touch worker. Decide against the same locked state.
#[repr(u8)]
#[derive(PartialEq)]
pub(super) enum Disposition {
    Rejected,
    Pending,
    Notify,
}

impl Rotation {
    pub(super) fn disposition(&self, accepted: bool) -> Disposition {
        if !accepted {
            Disposition::Rejected
        } else if self.view.pending {
            Disposition::Pending
        } else {
            Disposition::Notify
        }
    }

    pub(super) const NEW: Self = Self {
        view: View {
            geometry: Geometry::new(DEFAULT_ROTATION, 1),
            requested: Token {
                generation: 0,
                rotation: DEFAULT_ROTATION,
            },
            error: 0,
            pending: false,
            paused: false,
        },
        applying: None,
        initialized: false,
    };

    pub(super) fn machine(&self, out: &mut crate::snapshots::MachineSnapshot) {
        out.display_rotation = self.view.geometry.rotation;
        out.display_width = self.view.geometry.width;
        out.display_height = self.view.geometry.height;
        out.display_geometry_generation = self.view.geometry.generation;
        out.display_rotation_requested = self.view.requested.rotation;
        out.display_rotation_pending = self.view.pending.into();
        out.display_rotation_error = self.view.error;
    }

    pub(super) fn status(&self, out: &mut crate::snapshots::DataPlaneStatus) {
        if !self.initialized && self.view.requested.generation == 0 {
            return;
        }
        out.display_rotation = self.view.geometry.rotation;
        out.display_width = self.view.geometry.width;
        out.display_height = self.view.geometry.height;
        out.display_geometry_generation = self.view.geometry.generation;
        out.display_rotation_requested = self.view.requested.rotation;
        out.display_rotation_pending = self.view.pending.into();
        out.display_rotation_error = self.view.error;
    }

    pub(super) fn snapshot(&self) -> View {
        self.view
    }

    pub(super) fn initialize(&mut self, rotation: u8, started: bool, display: bool) -> bool {
        if rotation >= ROTATION_COUNT || started || display {
            return false;
        }
        let geometry = self.view.geometry;
        *self = Self::NEW;
        self.view.geometry = geometry;
        self.view.requested = Token {
            generation: 1,
            rotation,
        };
        true
    }

    fn set_applied(&mut self, rotation: u8) {
        let old = self.view.geometry;
        if old.rotation != rotation {
            self.view.geometry = Geometry::new(rotation, old.generation.wrapping_add(1).max(1));
        }
    }

    pub(super) fn opened(&mut self, rotation: u8, width: i32, height: i32) -> bool {
        self.initialized = true;
        let expected = Geometry::new(rotation, 0);
        if rotation >= ROTATION_COUNT
            || width != i32::from(expected.width)
            || height != i32::from(expected.height)
        {
            self.view.error = ROTATION_ERROR_CANVAS;
            return false;
        }
        self.set_applied(rotation);
        // A request may have raced the unlocked initial panel operation.
        self.reconcile();
        self.view.error = 0;
        true
    }

    fn reconcile(&mut self) {
        self.view.pending =
            self.applying.is_some() || self.view.geometry.rotation != self.view.requested.rotation;
    }

    pub(super) fn request(&mut self, rotation: u8, started: bool) -> bool {
        if !started || rotation >= ROTATION_COUNT {
            return false;
        }
        self.view.requested = Token {
            generation: self.view.requested.generation.wrapping_add(1).max(1),
            rotation,
        };
        self.view.error = 0;
        self.reconcile();
        true
    }

    pub(super) fn poll(&mut self) -> u8 {
        // The touch worker calls this even if it started after admission.
        // Keep its acknowledgement until it actually sees the release.
        self.view.paused = self.view.pending;
        if self.view.paused {
            PAUSED
        } else {
            u8::from(self.initialized)
        }
    }

    pub(super) fn begin(&mut self, token: Token, touch: bool) -> bool {
        if self.applying.is_some()
            || !self.view.pending
            || token != self.view.requested
            || (touch && !self.view.paused)
        {
            return false;
        }
        self.applying = Some(token);
        true
    }

    pub(super) fn complete(&mut self, token: Token, succeeded: bool) -> bool {
        if self.applying != Some(token) {
            return false;
        }
        self.applying = None;
        if succeeded {
            self.set_applied(token.rotation);
            self.view.error = 0;
        } else if self.view.requested == token {
            self.view.error = ROTATION_ERROR_CANVAS;
            self.view.pending = false;
            return true;
        }
        self.reconcile();
        true
    }
}
