@tool
extends Resource
## Standalone reusable Angara FX emitter asset (.tres).
## Stores a complete deep copy of an emitter (stages, modules, inputs, curves, dynamic inputs, renderers).

@export var schema_version: int = 1
@export var emitter_name: String = ""
@export var emitter: Resource = null
