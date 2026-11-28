"""Execute the bundled shaders with wgpu-native's Vulkan backend. No window or game."""

import argparse
from pathlib import Path
import numpy as np
from PIL import Image
import wgpu
from wgpu.backends.wgpu_native.extras import set_instance_extras
from scenes import WIDTH, HEIGHT, FAR, NEAR, FX, PROJECTION, buffers

SHADERS = Path(__file__).resolve().parents[2] / "mods/ssilvb/res"
W, H = WIDTH // 2, HEIGHT // 2


def uniforms(frame, delta):
    translation = np.eye(4)
    translation[0, 3] = delta
    matrices = [
        PROJECTION,
        np.linalg.inv(PROJECTION),
        PROJECTION @ translation,
        np.eye(4),
    ]
    data = b"".join(m.T.astype("<f4").tobytes() for m in matrices)
    data += np.array(
        [
            W,
            H,
            1 / W,
            1 / H,
            2,
            2,
            0.2,
            1.5,
            4,
            6,
            1.5,
            1.5,
            1 / 8,
            2.5,
            0,
            0.4,
            0.004,
            1.5,
            0.1,
            1,
            0.01,
            0.03,
            15000,
            40000,
        ],
        "<f4",
    ).tobytes()
    data += np.array([0, frame, 1 | 8 | (2 if frame else 0)], "<u4").tobytes()
    return (
        data
        + np.array(
            [
                0.06,
                0.8,
                0,
                10000,
                0.6,
                2.5,
                0.25,
                2,
                0.1,
                0.3,
                0.65,
                1.5,
                0.4,
                1,
                1,
                0,
                0,
            ],
            "<f4",
        ).tobytes()
    )


def hilbert():
    y, x = np.indices((64, 64))
    value = np.zeros_like(x)
    for level in (32, 16, 8, 4, 2, 1):
        a, b = (x & level) > 0, (y & level) > 0
        value += level**2 * ((3 * a) ^ b)
        x, y = np.where(a & ~b, 63 - x, x), np.where(a & ~b, 63 - y, y)
        x, y = np.where(b, x, y), np.where(b, y, x)
    return value.astype("u2")


class Chain:
    def __init__(self, device):
        self.device = device
        U = wgpu.TextureUsage

        def tex(name, fmt, size=(W, H), levels=1, extra=0):
            t = device.create_texture(
                label=name,
                size=(*size, 1),
                format=fmt,
                mip_level_count=levels,
                usage=U.TEXTURE_BINDING | U.COPY_SRC | U.COPY_DST | extra,
            )
            return t

        def storage(name, fmt, size=(W, H), levels=1):
            return tex(name, fmt, size, levels, U.STORAGE_BINDING)

        full = WIDTH, HEIGHT
        self.depth = tex("scene depth", "r32float", full)
        self.normal = tex("authored normal", "rgba8unorm", full)
        self.color = tex("scene", "rgba8unorm", full)
        self.final = tex("composite", "rgba8unorm", full, extra=U.RENDER_ATTACHMENT)
        self.lut = tex("Hilbert", "r16uint", (64, 64))
        self.upload(self.lut, hilbert())
        self.d = storage("depth mips", "r32float", levels=5)
        self.c = storage("radiance mips", "rgba16float", levels=5)
        self.n = storage("emitter normal mips", "rgba16float", levels=5)
        self.raw = storage("raw GI", "rgba16float")
        self.edges = storage("edges", "r32uint")
        self.denoised = storage("denoised GI", "rgba16float")
        self.partial = storage("sky sums", "rgba32float", (W // 8, H // 8))
        self.emissive = storage("emissive", "rgba16float", full)
        self.sky = [storage("sky", "rgba16float", (1, 1)) for i in range(2)]
        self.probe = [storage("probe", "rgba32float", (8, 1)) for i in range(2)]
        self.hist = [storage("history", "rgba16float", full) for i in range(2)]
        self.zhist = [storage("history depth", "r32float", full) for i in range(2)]
        self.u = device.create_buffer(
            size=len(uniforms(0, 0)),
            usage=wgpu.BufferUsage.UNIFORM | wgpu.BufferUsage.COPY_DST,
        )
        self.pipelines = {}
        for file, entries in {
            "preprocess_depth": ["preprocess_depth", "downsample_mip4"],
            "preprocess_color": [
                "prefilter_color",
                "reduce_color",
                "reduce_sky",
                "accumulate_probe",
            ],
            "ssilvb": ["ssilvb"],
            "denoise": ["spatial_denoise"],
            "temporal": ["temporal_accumulate"],
        }.items():
            shader = device.create_shader_module(
                code=(SHADERS / (file + ".wgsl")).read_text()
            )
            for entry in entries:
                self.pipelines[entry] = device.create_compute_pipeline(
                    layout="auto", compute={"module": shader, "entry_point": entry}
                )
        shader = device.create_shader_module(
            code=(SHADERS / "composite.wgsl").read_text()
        )
        blend = dict(
            color=dict(
                src_factor="one-minus-dst", dst_factor="src-alpha", operation="add"
            ),
            alpha=dict(src_factor="zero", dst_factor="one", operation="add"),
        )
        self.composite = device.create_render_pipeline(
            layout="auto",
            vertex=dict(module=shader, entry_point="vs_main"),
            fragment=dict(
                module=shader,
                entry_point="fs_main",
                targets=[dict(format="rgba8unorm", blend=blend)],
            ),
        )

    def upload(self, tex, a):
        self.device.queue.write_texture(
            {"texture": tex},
            np.ascontiguousarray(a),
            {"bytes_per_row": a.strides[0]},
            tex.size,
        )

    def read(self, tex, dtype, channels):
        width, height, _ = tex.size
        stride = width * channels * np.dtype(dtype).itemsize
        data = self.device.queue.read_texture(
            {"texture": tex}, {"bytes_per_row": stride}, tex.size
        )
        return np.frombuffer(data, dtype).reshape(height, width, channels).copy()

    def group(self, pipeline, bindings):
        entries = []
        for binding, resource in bindings.items():
            if isinstance(resource, wgpu.GPUTexture):
                resource = resource.create_view()
            elif resource is self.u:
                resource = {"buffer": self.u}
            entries.append({"binding": binding, "resource": resource})
        return self.device.create_bind_group(
            layout=pipeline.get_bind_group_layout(0), entries=entries
        )

    def render(self, scene, frame, x, prev):
        depth, norm, color = buffers(scene, x)
        for tex, data in [
            (self.depth, depth),
            (self.normal, norm),
            (self.color, color),
        ]:
            self.upload(tex, data)
        self.device.queue.write_buffer(self.u, 0, uniforms(frame, x - prev))
        enc = self.device.create_command_encoder()
        comp = enc.begin_compute_pass()

        def run(name, bindings, width=W, height=H, group_size=8):
            pipeline = self.pipelines[name]
            comp.set_pipeline(pipeline)
            comp.set_bind_group(0, self.group(pipeline, bindings))
            comp.dispatch_workgroups(
                (width + group_size - 1) // group_size,
                (height + group_size - 1) // group_size,
            )

        d, c, n = [
            [tex.create_view(base_mip_level=i, mip_level_count=1) for i in range(5)]
            for tex in (self.d, self.c, self.n)
        ]
        wr, rd = frame % 2, 1 - frame % 2
        run(
            "preprocess_depth",
            dict(enumerate([self.depth, *d[:4], self.u])),
            group_size=16,
        )
        run("downsample_mip4", {6: d[3], 7: d[4]}, W >> 4, H >> 4)
        run(
            "prefilter_color",
            {
                0: self.color,
                1: c[0],
                2: self.u,
                8: d[0],
                9: self.emissive,
                10: self.partial,
                18: self.normal,
                19: n[0],
            },
        )
        run(
            "reduce_sky",
            {2: self.u, 11: self.partial, 12: self.sky[rd], 13: self.sky[wr]},
            1,
            1,
        )
        for i in range(1, 5):
            run("reduce_color", {3: c[i - 1], 4: c[i]}, W >> i, H >> i)
            run("reduce_color", {3: n[i - 1], 4: n[i]}, W >> i, H >> i)
        run(
            "accumulate_probe",
            {
                2: self.u,
                14: self.c,
                15: self.probe[rd],
                16: self.sky[wr],
                17: self.probe[wr],
            },
            1,
            1,
        )
        run(
            "ssilvb",
            dict(
                enumerate(
                    [
                        self.d,
                        self.lut,
                        self.raw,
                        self.edges,
                        self.u,
                        self.normal,
                        self.c,
                        self.sky[wr],
                        self.probe[wr],
                        self.n,
                    ]
                )
            ),
        )
        run(
            "spatial_denoise",
            dict(enumerate([self.raw, self.edges, self.denoised, self.u])),
        )
        run(
            "temporal_accumulate",
            dict(
                enumerate(
                    [
                        self.denoised,
                        self.hist[rd],
                        d[0],
                        self.depth,
                        self.hist[wr],
                        self.u,
                        self.zhist[rd],
                        self.zhist[wr],
                    ]
                )
            ),
            WIDTH,
            HEIGHT,
        )
        comp.end()
        enc.copy_texture_to_texture(
            {"texture": self.color}, {"texture": self.final}, self.color.size
        )
        render = enc.begin_render_pass(
            color_attachments=[
                dict(view=self.final.create_view(), load_op="load", store_op="store")
            ]
        )
        render.set_pipeline(self.composite)
        render.set_bind_group(
            0,
            self.group(
                self.composite,
                dict(
                    enumerate(
                        [
                            self.hist[wr],
                            d[0],
                            self.depth,
                            self.u,
                            self.color,
                            self.normal,
                            self.c,
                            self.probe[wr],
                        ]
                    )
                ),
            ),
        )
        render.draw(3)
        render.end()
        self.device.queue.submit([enc.finish()])
        return self.read(self.hist[wr], "f2", 4)[..., :3].astype("f4"), self.read(
            self.raw, "f2", 4
        )[..., :3].astype("f4")


def check_reprojection(chain, x, prev, frame):
    # Independent visibility oracle: find taps covering the same static world point in
    # the preceding analytic G-buffer. Exclude ambiguous depth/silhouette boundaries.
    depth = buffers("grass", x)[0]
    z = NEAR * FAR / (depth * (FAR - NEAR) + NEAR)
    prior = buffers("grass", prev)[0]
    old_z = NEAR * FAR / (prior * (FAR - NEAR) + NEAR)
    yy, xx = np.indices(depth.shape)
    previous_x = xx + (x - prev) * FX * WIDTH / (2 * z)
    left = np.floor(previous_x).astype(int)
    inside = (left >= 0) & (left < WIDTH - 1)
    diffs = [np.abs(old_z[yy, np.clip(left + i, 0, WIDTH - 1)] / z - 1) for i in (0, 1)]
    exposed = inside & (np.minimum(*diffs) > 0.08)
    same = inside & (np.maximum(*diffs) < 0.003)
    rejection = chain.read(chain.zhist[frame % 2], "f4", 1)[..., 0] < 0
    if exposed.sum() < 50 or same.sum() < 500:
        raise RuntimeError("Insufficient pan coverage")
    accepted_wrong = np.count_nonzero(~rejection & exposed)
    rejected_wrong = np.count_nonzero(rejection & same)
    if accepted_wrong or rejected_wrong:
        raise RuntimeError(
            f"Depth reprojection errors: {accepted_wrong} leaked, {rejected_wrong} rejected"
        )
    return int(exposed.sum()), int(same.sum())


def check_mixed_history(device):
    # A half-pixel pan places the old bilinear footprint astride two surfaces.
    # Green belongs exclusively to the distant surface. Any green surviving at
    # the test pixel is a leak, even if the rejection visualization looks right.
    chain = Chain(device)
    z = 200.0
    depth = NEAR * (FAR / z - 1) / (FAR - NEAR)
    chain.upload(chain.depth, np.full((HEIGHT, WIDTH), depth, "f4"))
    old_depth = np.full((HEIGHT, WIDTH), z, "f4")
    old_depth[:, 101:] = z + 80
    old_color = np.zeros((HEIGHT, WIDTH, 4), "f2")
    old_color[:, :101, 0] = 0.3
    old_color[:, 101:, 1] = 1
    old_color[..., 3] = 1
    chain.upload(chain.hist[0], old_color)
    chain.upload(chain.zhist[0], old_depth)
    device.queue.write_buffer(chain.u, 0, uniforms(3, z / (FX * WIDTH)))
    pipeline = chain.pipelines["temporal_accumulate"]
    d0 = chain.d.create_view(base_mip_level=0, mip_level_count=1)
    group = chain.group(
        pipeline,
        dict(
            enumerate(
                [
                    chain.denoised,
                    chain.hist[0],
                    d0,
                    chain.depth,
                    chain.hist[1],
                    chain.u,
                    chain.zhist[0],
                    chain.zhist[1],
                ]
            )
        ),
    )
    enc = device.create_command_encoder()
    comp = enc.begin_compute_pass()
    comp.set_pipeline(pipeline)
    comp.set_bind_group(0, group)
    comp.dispatch_workgroups(WIDTH // 8, HEIGHT // 8)
    comp.end()
    device.queue.submit([enc.finish()])
    # An uncovered pixel blends the correct red tap with fresh neutral GI at 50% coverage.
    result = chain.read(chain.hist[1], "f2", 4)[100, 100, :3]
    if not np.allclose(result, [0.15, 0, 0], atol=0.001):
        raise RuntimeError(
            f"Mixed-depth history leaked or discarded the matching tap: {result}"
        )
    print(
        "Mixed-depth pan: retained valid red and rejected foreground/background colour leakage"
    )


def check_goldens(output):
    images = sorted((Path(__file__).parent / "golden").glob("*.png"))
    if len(images) != 8:
        raise RuntimeError("Expected eight checked-in golden images")
    for path in images:
        actual = np.asarray(Image.open(output / path.name), dtype="f4")
        expected = np.asarray(Image.open(path), dtype="f4")
        diff = np.abs(actual - expected)
        # Allow differences in transcendental functions across Vulkan drivers.
        if diff.mean() > 1.25 or np.percentile(diff, 99) > 8:
            raise RuntimeError(
                f"Golden mismatch {path.name}: MAE {diff.mean():.3f}, p99 {np.percentile(diff, 99)}"
            )


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    set_instance_extras(backends=["Vulkan"], flags=["Validation", "Debug"])
    adapter = wgpu.gpu.request_adapter_sync()
    assert adapter.info["backend_type"] == "Vulkan", adapter.info
    print(adapter.info, flush=True)
    device = adapter.request_device_sync()
    for scene in ("cornell", "grass"):
        chain = Chain(device)
        prev = 0
        sequence = []
        raw_sequence = []
        for frame in range(57):
            x = max(0, frame - 40) * 2.75
            gi, raw = chain.render(scene, frame, x, prev)
            if not np.isfinite(gi).all() or not np.isfinite(raw).all():
                raise RuntimeError("Non-finite GI")
            if scene == "grass" and frame == 48:
                exposed, same = check_reprojection(chain, x, prev, frame)
                print(
                    f"Grass pan: rejected all {exposed} newly exposed pixels, retained all {same} matched pixels"
                )
            sequence.append(gi)
            raw_sequence.append(raw)
            if frame in (39, 48, 56):
                rgb = chain.read(chain.final, "u1", 4)[..., :3]
                Image.fromarray(rgb).save(args.output / f"{scene}-{frame}-final.png")
                for label, values in [("raw", raw), ("gi", gi)]:
                    pixels = (
                        (np.clip(values, 0, 1) ** (1 / 2.2) * 255).round().astype("u1")
                    )
                    Image.fromarray(pixels).save(
                        args.output / f"{scene}-{frame}-{label}.png"
                    )
            prev = x
        hist = np.stack(sequence)
        raw = np.stack(raw_sequence)
        if raw.max() < 0.01 or hist.max() < 0.01:
            raise RuntimeError("Missing bounce in " + scene)
        flicker = np.abs(np.diff(hist[20:40], axis=0)).mean()
        if (
            flicker > 0.00015
            or flicker >= 0.15 * np.abs(np.diff(raw[20:40], axis=0)).mean()
        ):
            raise RuntimeError("Still-camera temporal regression in " + scene)
        print(
            scene,
            "still temporal MAE",
            flicker,
            "raw",
            np.abs(np.diff(raw[20:40], axis=0)).mean(),
            flush=True,
        )
    check_mixed_history(device)
    check_goldens(args.output)


if __name__ == "__main__":
    main()
