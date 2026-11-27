# Source payload contract (A ↔ N)

Contract version: **1** · Owner: exec-angara (`opensource/angara-fx`) · Consumer/writer of new sidecars: exec-niagara.
Any format change goes to both executors through the orchestrator before it is applied.

## 1. Types and addresses

| Role | Path | Notes |
|---|---|---|
| Canonical payload | `res://addons/angara_fx/document/source_payload.gd` | `@tool`, `extends Resource`, `@export_storage var fields: Dictionary = {}`. Own new UID (shipped in the core ZIP). |
| Legacy payload | `res://addons/niagara_bridge/document/source_payload.gd` | Exactly two lines: `@tool` and `extends "res://addons/angara_fx/document/source_payload.gd"`. Shipped with `.uid` = **`uid://y8hqedwx8hau`**. |
| Compat folder content from core | only the two legacy files above | `nb_import_plan.gd` + `.uid` in that folder belong to N. No `plugin.cfg`, `.gdextension` or DLL in the compat folder. |

Type checks in readers accept the canonical script and any script inheriting it (so the legacy script is accepted).

## 2. `fields`

- Key: field name (`StringName`; readers accept `String` too). Value: `PackedByteArray` = lossless `var_to_bytes(Dictionary)` of that field.
- Effect system fields, **in writing order**: `source_snapshot`, `source_renderer_order`, `source_execution`, `source_baseline`.
- Emitter field: `source_rng_contracts`.
- Only the consumer of a field decodes it (`bytes_to_var`).

## 3. Document API (`nb_effect.gd`, `nb_emitter.gd`)

Properties/methods: `source_payload: Resource`, `source_changes: Dictionary`, `attach_source_payload(payload)`.

- Reading: a field explicitly changed overrides the payload base; otherwise the decoded payload value is returned.
- Preserved: explicit `{}` (clearing a dictionary), in-place mutation of the returned dictionary, plain inline fields absent from the payload (old inline documents keep working, mixed inline/external allowed per field).
- `source_changes` serializes only fields whose current value differs (`var_to_bytes`) from the payload bytes.
- Fields present in the payload are not stored inline (storage usage removed for them).
- Missing or corrupt external resource (null payload with sidecar path, wrong type, non-`PackedByteArray` value, undecodable bytes): diagnosable error (`push_error` with document path and field) **before** save or reimport proceeds.
- Plain save/load in A keeps the existing sidecar and edits; a new document in A may stay inline. The core never depends on the importer for saving.

## 4. New external payloads (created by N only)

- Sidecar file name: `source_payloads/<logical_id>.res`, where `logical_id = sha256_hex(var_to_bytes(fields))` with `fields` built in canonical order above (keys `StringName`). Saved with compression.
- `logical_id` ≠ SHA-256 of the physical `.res` file; the physical hash is used for integrity and rollback.
- External is used only when the total encoded bytes (sum of PackedByteArray.size() over all fields of one document/emitter) **strictly exceed 16 384** (`total > 16384`; exactly 16 384 stays inline); small, empty or other-typed values stay inline.
- N creates new payloads with the **canonical** script. A legacy sidecar (35 existing `.res`, legacy script) may be reused unchanged on reimport.

## 5. Control examples

Reproduce with `godot --headless --path <A> --script res://docs/source_payload_contract_examples.gd` (Godot 4.7.2). Values below were produced by it.

Canonical-order `fields` (each value is `var_to_bytes` of the dictionary shown):

| Field | Dictionary | bytes | sha256 of bytes |
|---|---|---|---|
| `source_snapshot` | `{"rev":1,"name":"ctrl","values":[1,2.5,"x"]}` | 104 | `79519a5845b0c79aaf67f9a69d311b18e241f456e907cbd1030681e77e3eb491` |
| `source_renderer_order` | `{"order":["a","b"]}` | 56 | `c8f82a2ebd409745abf92625cb1f460b5fc84671ad7d3fe8cb3b3ca6f60a46ae` |
| `source_execution` | `{}` | 8 | `4d159113222bfeb85fbe717cc2393ee8a6a85b7ce5ac1791c4eade5e3dd6de41` |
| `source_baseline` | `{"k":{"nested":true}}` | 52 | `0e0fa86a3c22db0aa6db57d4eff831b0d7e313ddde62ae0ad5a25a86477411ff` |

`logical_id` = `a2ea5c5fa04630d6c104c843fc26d4f70f089062dc7194b4ad3b046d66e47844`
→ `source_payloads/a2ea5c5fa04630d6c104c843fc26d4f70f089062dc7194b4ad3b046d66e47844.res`.
(Control fields are far below 16 384 bytes, so in a real import they would stay inline; the example fixes only the hashing recipe.)

### 5.0 Threshold boundary (size-only fixture)

One field `source_snapshot` = N filler bytes (`needs_external` in the examples script): N=16383 → inline; **N=16384 → inline**; N=16385 → external sidecar.

### 5.1 Inline (legacy documents, no payload)

```
[ext_resource ... nb_effect.gd ... id="1"]
[resource]
script = ExtResource("1")
source_snapshot = { "rev": 1, "name": "ctrl", "values": [1, 2.5, "x"] }
source_execution = {}
```
Expected: `source_payload == null`; `effect.source_snapshot == {"rev":1,"name":"ctrl","values":[1,2.5,"x"]}`; `source_execution == {}`; `source_baseline == {}` (absent → empty); saving keeps inline values and writes no `source_payload`.

### 5.2 Legacy (existing 35 `.res`)

`source_payload` is an `ExtResource` whose script is the **legacy** path above (`uid://y8hqedwx8hau`). Expected: loads with the core ZIP alone (no N); `fields` has the system field names (effect) or `source_rng_contracts` (emitter); `bytes_to_var(fields[k])` equals the reference values recorded from the old installation; physical SHA-256 of each file unchanged after load/save of the owner document.

### 5.3 Canonical

Same as legacy, but the script is `res://addons/angara_fx/document/source_payload.gd`, `fields` as in the table above. Expected on a document with this payload:
- `effect.source_snapshot == {"rev":1,"name":"ctrl","values":[1,2.5,"x"]}`, `effect.source_renderer_order == {"order":["a","b"]}`, `effect.source_execution == {}`, `effect.source_baseline == {"k":{"nested":true}}`.
- After `effect.source_snapshot["rev"] = 2` (in place) → `effect.source_changes == {&"source_snapshot": {"rev":2,...}}`; after save + reopen `effect.source_snapshot["rev"] == 2`, other fields unchanged, the sidecar file unchanged.
- After `effect.source_baseline = {}` → `source_changes[&"source_baseline"] == {}`; reopen gives `{}`.
- Mixed: a field present in payload plus an inline field not in the payload both read correctly.

## 6. Verification A performs (before handing the ZIP to N)

35 files: list of paths, physical SHA-256, field names and decoded values recorded on the old setup; opened in a clean project with one ZIP in a new process and compared; `.tres` API checks for effect/emitter, mixed record, cleared dictionary, in-place edit after save/restart; sidecar-disappearance error on an isolated fixture. Mass conversion of `.res` is out of scope.


## 7. Diagnostics API (contract v1.1, additive; the format is unchanged)

Documents derived from `source_backed_resource.gd` expose:

- `source_problems() -> PackedStringArray`: empty when healthy. Reports a missing sidecar file (also when the payload failed to load and `source_payload == null`, found through the document's dependency list), a resource of the wrong type, a field that is not a non-empty `PackedByteArray`, and bytes that do not decode to a `Dictionary`.
- `validate_source() -> bool`: `push_error` for every problem (document path and field name), returns `true` when healthy. Importers should call it before a reimport or save proceeds.
- Reading an unreadable field never returns `null`: it logs one `push_error` (document path, field, reason), returns `{}`, and the field is never written back as a change.

Revision history: v1 (`bdd9fa1`); v1.1 repairs two garbled sentences in sections 4 and 5.0 (threshold wording unchanged) and adds this section.