"""Generated from protocol_schema.json; do not edit by hand."""
PROTOCOL_SCHEMA_VERSION = 1

BUILTIN_FRAME_ROWS = (
    ('lcc_command', 'lcc_to_gicar', 5, 128, 0, 3, 4, 127, 10000, (0, 127, 127, 127, 0), (255, 127, 127, 127, 127), 'confirmed', 'docs/protocol-mapping.md#framing'),
    ('gicar_reply', 'gicar_to_lcc', 18, 129, 0, 16, 17, 127, 25000, (0, 127, 127, 127, 127, 127, 127, 127, 127, 127, 127, 127, 127, 127, 127, 127, 127, 0), (255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 127), 'confirmed', 'docs/protocol-mapping.md#framing'),
)

BUILTIN_SIGNAL_ROWS = (
    ('manometer_light', 'lcc_command', 'lcc_to_gicar', 1, 1, 0, 'boolean', None, None, 'inferred', 'docs/protocol-mapping.md#lcc-to-gicar'),
    ('top_brew_led', 'lcc_command', 'lcc_to_gicar', 2, 1, 0, 'boolean', None, None, 'confirmed', 'docs/protocol-mapping.md#lcc-to-gicar'),
    ('bottom_hot_water_led', 'lcc_command', 'lcc_to_gicar', 2, 2, 1, 'boolean', None, None, 'confirmed', 'docs/protocol-mapping.md#lcc-to-gicar'),
    ('middle_steam_led', 'lcc_command', 'lcc_to_gicar', 2, 4, 2, 'boolean', None, None, 'confirmed', 'docs/protocol-mapping.md#lcc-to-gicar'),
    ('light_group', 'lcc_command', 'lcc_to_gicar', 2, 7, 0, 'unsigned', 0, 7, 'confirmed', 'docs/protocol-mapping.md#lcc-to-gicar'),
    ('heater_request', 'lcc_command', 'lcc_to_gicar', 2, 8, 3, 'boolean', None, None, 'inferred', 'docs/protocol-mapping.md#lcc-to-gicar'),
    ('brew_path_pump', 'lcc_command', 'lcc_to_gicar', 2, 16, 4, 'boolean', None, None, 'confirmed', 'docs/protocol-mapping.md#lcc-to-gicar'),
    ('brew_path_valve', 'lcc_command', 'lcc_to_gicar', 2, 32, 5, 'boolean', None, None, 'confirmed', 'docs/protocol-mapping.md#lcc-to-gicar'),
    ('brew_button', 'gicar_reply', 'gicar_to_lcc', 1, 8, 3, 'boolean', None, None, 'observed', 'docs/protocol-mapping.md#gicar-to-lcc'),
    ('steam_button', 'gicar_reply', 'gicar_to_lcc', 1, 16, 4, 'boolean', None, None, 'observed', 'docs/protocol-mapping.md#gicar-to-lcc'),
    ('hot_water_button', 'gicar_reply', 'gicar_to_lcc', 1, 32, 5, 'boolean', None, None, 'inferred', 'docs/protocol-mapping.md#gicar-to-lcc'),
)
