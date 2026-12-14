"""Verify baked Niagara curl fields or generate separate analytic fixtures."""
import argparse
import math
import hashlib
from array import array
import sys
from pathlib import Path

OUTPUT = Path(__file__).resolve().parents[1] / "addons/angara_fx/data/vector_fields"
# Each amplitude is perpendicular to its wave vector, so every term is divergence-free.
# Integer frequencies and phases close the field continuously at every tile boundary.
MODES = (
    ((1, 1, 0), (5, -5, 3), 7),
    ((0, 1, 2), (3, -4, 2), 39),
    ((2, 0, 1), (-2, 4, 4), 81),
    ((1, -2, 1), (3, 2, 1), 21),
    ((3, 1, -1), (1, -2, 1), 99),
    ((-1, 2, 3), (2, 1, 0), 61),
)
PERIOD = 128
WAVE = tuple(round(1024 * math.sin(math.tau * i / PERIOD)) for i in range(PERIOD))


def resource(size):
    header = f'''[gd_resource type="Resource" format=3]

[ext_resource type="Script" path="res://addons/angara_fx/document/nb_vector_field.gd" id="field"]

[resource]
script = ExtResource("field")
size = Vector3i({size}, {size}, {size})
bounds_min = PackedFloat64Array(-500, -500, 0)
bounds_max = PackedFloat64Array(500, 500, 1000)
vectors_xyz = PackedFloat32Array('''
    # Sample voxel centres, matching the CPU trilinear sampler and GPU texture lookup.
    centres = [(2 * i + 1) * (PERIOD // (2 * size)) for i in range(size)]
    rows = []
    for z in centres:
        for y in centres:
            row = []
            for x in centres:
                vx = vy = vz = 0
                for (kx, ky, kz), (ax, ay, az), phase in MODES:
                    wave = WAVE[(kx*x + ky*y + kz*z + phase) % PERIOD]
                    vx += ax * wave
                    vy += ay * wave
                    vz += az * wave
                row.extend(f"{v / 16384:.6f}" for v in (vx, vy, vz))
            rows.append(", ".join(row))
    return header + ",\n".join(rows) + ")\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="verify the checked-in text resources")
    parser.add_argument("--output-dir", type=Path, help="write synthetic analytic fixtures here")
    args = parser.parse_args()
    if not args.check and (not args.output_dir or args.output_dir.resolve() == OUTPUT.resolve()):
        parser.error("choose --check or a separate --output-dir for analytic fixtures")
    # SHA-256 of little-endian float32 XYZ triples decoded from the UE 5.8
    # TilingCurl uassets' float16 RGBA bulk data, in voxel storage order.
    reference = {
        16: "907961faa830f34ff496637837b760b60b352de159e82742de532eb17a109594",
        32: "c91e5c5208148b80ceb8b03d6cb2b52f83dfcce50ca01968d56802a645e2097f",
        64: "f5dcdc77bb0ca81c37886af2a6b86c59d6e628f47cc32614871618fd96e477e6",
    }
    for size in (16, 32, 64):
        if args.check:
            path = OUTPUT / f"TilingCurl{size}.tres"
            text = path.read_text(encoding="utf-8")
            raw = text.split("vectors_xyz = PackedFloat32Array(", 1)[1].split(")", 1)[0]
            values = array("f", map(float, raw.split(",")))
            if sys.byteorder != "little":
                values.byteswap()
            if len(values) != size ** 3 * 3 or hashlib.sha256(values).hexdigest() != reference[size]:
                raise SystemExit(f"Voxel data differs from the UE source field: {path}")
            for field in (f"size = Vector3i({size}, {size}, {size})",
                          "bounds_min = PackedFloat64Array(-500, -500, 0)",
                          "bounds_max = PackedFloat64Array(500, 500, 1000)"):
                if field not in text.splitlines():
                    raise SystemExit(f"Field metadata mismatch in {path}: {field}")
        else:
            args.output_dir.mkdir(parents=True, exist_ok=True)
            path = args.output_dir / f"TilingCurl{size}.tres"
            path.write_bytes(resource(size).encode("utf-8"))
        print(f"{size}^3: {path.name}")


if __name__ == "__main__":
    main()
