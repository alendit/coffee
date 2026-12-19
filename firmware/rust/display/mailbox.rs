//! The parser and the renderer own separate command buffers. The UI
//! mutex protects only the retained layout and the two bounded copies.
#![forbid(unsafe_code)]
use super::{admit, rotation::Geometry};
use crate::snapshots::{DisplayLayout as Layout, Graph, UiCommand};

const _: () = {
    assert!(size_of::<Graph>() == 684);
    assert!(size_of::<Layout>() == 15416);
    assert!(core::mem::offset_of!(Layout, generation) == 15404);
};

pub(super) struct Frame<'a> {
    commands: &'a [UiCommand],
    graph: Option<&'a Graph>,
    geometry: u32,
}

impl<'a> Frame<'a> {
    pub(super) fn admit(
        commands: &'a [UiCommand],
        graph: Option<&'a Graph>,
        expected: u32,
        current: Geometry,
    ) -> Option<Self> {
        if !current.valid()
            || (expected != 0 && current.generation != expected)
            || !admit::valid(commands, current.width, current.height, graph.is_some())
        {
            return None;
        }
        Some(Self {
            commands,
            graph,
            geometry: current.generation,
        })
    }
}

impl Layout {
    pub(super) fn publish(&mut self, frame: Frame<'_>) -> bool {
        let n = frame.commands.len();
        let Some(active) = self.commands.get_mut(..n) else {
            return false;
        };
        if usize::from(self.count) == n
            && self.geometry_generation == frame.geometry
            && active == frame.commands
            && frame.graph.is_none_or(|g| g == &self.graph)
        {
            return true;
        }
        active.copy_from_slice(frame.commands);
        if let Some(graph) = frame.graph {
            self.graph = *graph;
        } else {
            self.graph.trace.fill(0);
            self.graph.pump_trace.fill(0);
            self.graph.pressure_trace.fill(0);
            self.graph.weight_trace.fill(0);
            self.graph.inlet_trace.fill(0);
            self.graph.target_pressure_trace.fill(0);
        }
        self.count = n as u16;
        self.geometry_generation = frame.geometry;
        self.generation = self.generation.wrapping_add(1);
        true
    }

    pub(super) fn invalidate(&mut self) {
        self.count = 0;
    }

    pub(super) fn snapshot(&self, out: &mut Self, geometry: u32) -> bool {
        if self.count == 0 || self.geometry_generation != geometry {
            return false;
        }
        if out.generation != self.generation || out.geometry_generation != geometry {
            let n = usize::from(self.count);
            let (Some(src), Some(dst)) = (self.commands.get(..n), out.commands.get_mut(..n)) else {
                return false;
            };
            dst.copy_from_slice(src);
            out.graph = self.graph;
            out.count = self.count;
            out.geometry_generation = geometry;
            out.generation = self.generation;
        }
        true
    }
}
