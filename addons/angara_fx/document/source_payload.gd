@tool
extends Resource

## Each entry holds one losslessly encoded Godot Dictionary (`var_to_bytes`).
## The enclosing .res is compressed by ResourceSaver. Only consumers of a field
## decode it. See docs/source_payload_contract.md.
@export_storage var fields: Dictionary = {}
