extends SceneTree
## UE 5.9 schedules event births before executing any whole-buffer updates.
const Emitter = preload("res://addons/angara_fx/document/nb_emitter.gd")
var checks := 0
var failures := 0

class Receiver extends Node:
	var _particle_readers := NBNativeVMReaders.new()
	var _native_events := NBNativeVMEvents.new()
	var _tick := 4
	var scheduled := []
	var problems := []
	func _native_vm_frame(_state, _delta, _time) -> Dictionary:
		return {}
	func _spawn_events(_state, rows, _delta) -> void:
		scheduled.append_array(rows)
	func _native_vm_failure(_state, errors) -> void:
		problems.append_array(errors)

func _initialize() -> void:
	run.call_deferred()

func check(ok: bool, message: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		printerr("FAIL ", message)

func dispatch(receiver: Receiver, mode: String, amount: int, limit: int, state: int) -> Array:
	var source := Emitter.new()
	source.display_name = "Receiver"
	var handler := {"execution_mode":mode, "index":0, "source_emitter":"Source", "source_event":"DeathEvent",
		"spawn_number":amount, "min_spawn_number":0, "random_spawn_number":false, "max_events_per_frame":limit}
	var plan := {"source":source, "source_rng":{"vm_stages":{"ParticleEvent:0":{"event_handler":handler}}}}
	var emitter := {"lifecycle":{"ExecutionState":state}, "plan":plan, "vm_previous_parameters":{},
		"particles":[], "vm_spawn_batches":[], "vm_ids":NBNativeVMIDs.new(), "emitted":0}
	receiver.scheduled = []
	NBNativeEffectController.run_vm(receiver,emitter,1.0/60.0,5.0/60.0)
	return receiver.scheduled

func run() -> void:
	var receiver := Receiver.new()
	var data := {"float32":[PackedFloat32Array([1.0,4.0,9.0])], "int32":[]}
	check(receiver._native_events.publish("Source",{"DeathEvent":{"count":3,"data":data}}).is_empty(), "Valid input rows")
	for mode in ["EveryParticle","SpawnedParticles"]:
		var rows := dispatch(receiver,mode,2,0,0)
		check(rows.size() == 3, "%s reads the three events" % mode)
		for i in rows.size():
			check(rows[i].event_index == i and rows[i].count == 2 and rows[i].handler == "ParticleEvent:0",
				"Births preserve handler and input order")
			check(rows[i].event_input.float32[0][i] == data.float32[0][i], "Births reference the event columns")
		check(dispatch(receiver,mode,1,2,0).size() == 2, "Respect MaxEventsPerFrame")
		check(dispatch(receiver,mode,0,0,0).is_empty(), "Zero count schedules no births")
		check(dispatch(receiver,mode,1,0,1).is_empty(), "Inactive receivers cannot spawn")
		check(dispatch(receiver,mode,3,0,4).is_empty(), "Disabled receivers cannot accept event births")
	check(receiver.problems.is_empty(), "Native dispatch %s" % [receiver.problems])
	receiver.free()
	print("Event spawn modes | checks ", checks, " | failures ", failures)
	quit(1 if failures else 0)
