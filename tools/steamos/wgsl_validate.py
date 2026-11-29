#!/usr/bin/env python3
"""wgsl_validate.py <file.wgsl>...: compile each shader with wgpu (naga) on the local GPU; exit 1 on any failure."""
import sys, wgpu
adapter = wgpu.gpu.request_adapter_sync(power_preference="high-performance")
device = adapter.request_device_sync()
ok = True
for path in sys.argv[1:]:
    src = open(path).read()
    try:
        m = device.create_shader_module(code=src)
        info = m.get_compilation_info() if hasattr(m, "get_compilation_info") else []
        print("OK", path, info)
    except Exception as e:
        ok = False
        print("FAIL", path, e)
sys.exit(0 if ok else 1)
