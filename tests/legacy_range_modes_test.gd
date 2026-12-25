extends SceneTree
## A legacy scalar range can evaluate both draws with deterministic randomness disabled.
const INFO := "GetRandomInfo_A1_Func"
const RANGE := "RandomRangeFloat_B2_Func"
const INFO_BODY := """
bool enabled=DEFAULT_VALUE;
int automatic=0;
bool inherit=NiagaraAll(In_RandomnessMode == automatic);
bool automaticSeed=enabled && inherit;
int force=1;
bool explicitlySeeded=NiagaraAll(In_RandomnessMode == force);
bool useSeed=automaticSeed || explicitlySeeded;
int seed;
if(In_OverrideSeed){seed=In_Seed;}else{seed=Context.MapSpawn.Emitter.RandomSeed;}
int firstZero=0; int secondZero=0;
int a; int b; int c;
if(In_FixedOverrideSeed){a=seed; b=firstZero; c=secondZero;}
else{a=Context.MapSpawn.Particles.UniqueID; b=Context.MapSpawn.Engine.System.TickCount; c=seed;}
int offA=-1; int offB=-1; int offC=-1;
int i; int j; int k;
if(useSeed){i=a; j=b; k=c;}else{i=offA; j=offB; k=offC;}
NiagaraRandInfo result;
result.Seed1=i; result.Seed2=j; result.Seed3=k;
Out_RandomInfo=result;
Out_UseDeterministicRandoms=useSeed;
"""
const RANGE_BODY := """
int clock=(0);
bool enabled=DEFAULT_VALUE;
int particle=0;
int emitter=(0);
NiagaraRandInfo info;
bool seeded;
GetRandomInfo_A1_Func(In_Seed, clock, In_OverrideSeed, particle, emitter, In_FixedOverrideSeed, In_RandomnessMode, info, seeded, Context);
float extent=In_Max - In_Min;
int i; int j; int k;
i=info.Seed1; j=info.Seed2; k=info.Seed3;
float a=rand_float(extent, i, j, k);
float b=rand_float(extent);
float sampleValue;
if(seeded){sampleValue=a;}else{sampleValue=b;}
float outputValue=In_Min + sampleValue;
Out_Result=outputValue;
"""
var failures := 0
var checks := 0

func check(ok: bool, label: String) -> void:
	checks += 1
	if not ok:
		failures += 1
		printerr("FAIL ", label)

func inspect(functions: Dictionary, pins: Dictionary) -> Dictionary:
	return NBNativeLegacyRNGShape.inspect(RANGE, functions, pins)

func _initialize() -> void:
	for enabled in [false, true]:
		var flag := "true" if enabled else "false"
		var helpers := {RANGE:{"body":RANGE_BODY.replace("DEFAULT_VALUE", flag)},
			INFO:{"body":INFO_BODY.replace("DEFAULT_VALUE", flag)}}
		var pins := {"In_Seed":{"value":"71"}, "In_RandomnessMode":{"value":"0"},
			"In_OverrideSeed":{"value":"false"}, "In_FixedOverrideSeed":{"value":"false"}}
		var automatic := inspect(helpers, pins)
		check(automatic.get("primitive") == "rand_float" and automatic.get("type") == "float",
			"Recognize the scalar helper with default " + flag)
		check(automatic.get("unseeded") == (not enabled), "Respect the emitter default " + flag)
		check(automatic.get("map") == "Context.MapSpawn" and not automatic.has("override_seed"),
			"Read the authored spawn context")
		pins.In_RandomnessMode.value = "1"
		pins.In_OverrideSeed.value = "true"
		pins.In_FixedOverrideSeed.value = "true"
		var forced := inspect(helpers, pins)
		check(forced.get("unseeded") == false and forced.get("fixed") == true and forced.get("override_seed") == 71,
			"Explicit fixed seed overrides the emitter default")
		var invalid := helpers.duplicate(true)
		invalid[RANGE].body = invalid[RANGE].body.replace("In_Max - In_Min", "In_Max + In_Min")
		check(inspect(invalid, pins).is_empty(), "Reject a different range calculation")
		invalid = helpers.duplicate(true)
		invalid[INFO].body = invalid[INFO].body.replace("offB=-1", "offB=0")
		check(inspect(invalid, pins).is_empty(), "Reject a different seed assembly")
		if not enabled:
			invalid = helpers.duplicate(true)
			invalid[INFO].body = INFO_BODY.replace("DEFAULT_VALUE", "true")
			check(inspect(invalid, pins).is_empty(), "Reject a mismatched default and selector")
		var dynamic := pins.duplicate(true)
		dynamic.In_RandomnessMode.value = "Runtime.Mode"
		check(inspect(helpers, dynamic).is_empty(), "Reject an unproven mode")
		pins.erase("In_FixedOverrideSeed")
		check(inspect(helpers, pins).is_empty(), "Require the fixed override pin")
	print("Legacy range checks %d/%d" % [checks - failures,checks])
	quit(1 if failures else 0)
