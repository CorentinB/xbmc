# External video upscalers

The optional external upscaler interface is specific to the ordinary GBM
GL/GLES renderer. It does not change the default Kodi scaler or the DVBridge
colour/transport pipeline. It is intended for trusted, separately packaged
system-image resources, not installable or user-writable shaders.

The image may contain `/usr/share/cb1/external-upscalers/manifest.json`:

```json
{"api":1,"slots":[{"id":23,"label":"Example upscaler","signals":[0,1]}]}
```

API version 1 reserves stable setting IDs 23 and 24. The manifest can provide
one or both. IDs and labels must be unique; labels are printable ASCII (at most
64 bytes). Signal 0 denotes limited-range BT.709 SDR at 8 bits (the ordinary
renderer also accepts its existing unspecified SDR tags). Signal 1 denotes
limited-range BT.2020 non-constant-luminance PQ at 10 bits. HLG, other source
signal/colour domains, interlaced or rotated pictures, and DVBridge processing
modes are not admitted. The settings continue to default to Kodi. Absent or
invalid bundles do not provide external options.

A fixed `specialize.py` in the same directory is invoked with the system
Python executable in isolated mode, without a shell:

```
/usr/bin/python3 -I -B /usr/share/cb1/external-upscalers/specialize.py \
  SLOT SIGNAL SOURCE_W SOURCE_H TARGET_W TARGET_H \
  CROP_X CROP_Y CROP_W CROP_H MAX_TEXTURE MAX_SSBO
```

All 12 arguments are decimal integers. Source dimensions are the actual luma
texture dimensions. Target dimensions are those of the rendered video rect,
rounded and clipped as in libplacebo, not the framebuffer containing borders.
Crop is the integer approximation of the visible source rectangle in texture
pixels (x, y, width, height), used solely to determine enlargement; the renderer
still owns precise fractional placement, scaling and colour conversion. The
final two arguments are limits from the actual libplacebo GPU (maximum 2D
texture extent and maximum storage-buffer size, in bytes). The adapter must
validate its full internal resource requirements against those limits.

The adapter emits one complete mpv-format LUMA shader as raw stdout bytes only
(exit 0), or exits 2 if no shader is needed. All other results are treated as
unavailable. Every pass must have a unique, nonempty `//!DESC` (maximum 32
passes). The renderer verifies that all descriptions were actually present in
successful libplacebo dispatches for a render, not merely that the shader was
parsed. Generation is bounded to two seconds and 1 MiB. The last attempted key
(profile, signal, source and target dimensions) and its result are retained;
there is no adapter invocation for steady-state frames, viewport-only crop
changes, native resolution, or pure downscaling. Unsupported/failed requests
use Kodi scaling and do not report an external upscaler as applied.

The manifest and specialist script must be regular root-owned files, not
symlinks, and not group/world writable. The root is fixed and must be on the
trusted, immutable system image. Do not package licensed models, executable
adapters or private bundle locations in this source repository.
