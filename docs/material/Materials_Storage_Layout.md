# Storage layout 13: guide targets, header and record

Status: normative for OP4, 2026-12-09. It settles [overhaul plan](Materials_Overhaul_Plan.md) §16 items 7 and 17 and
gives OD5 its byte numbers (section 7). Section 9 lists the plan changes. It stores the
[normal form](Materials_Normal_Form.md) (its terms: closure, split, path, presence fraction `f`, top, cover) in the
per-frame record pool of [the storage spike](Materials_Overhaul_Storage.md) (OD4).

The CPU encoder and decoder are `Plugins/Materials/SlabCore/{include/ORGMaterials/Slab/SlabRecord.h, src/SlabRecord.cpp}`. The
proof is `SlabRecordTests` (SlabCore's standalone build, about 0.1 s). It checks every bound in section 6 and prints the
tables of sections 6 and 7. The GPU twin (`slabStorage.hlsli`) is OP4's; it must match this text bit for bit.

Layout 7 replaced layout 6 (`SlabStorage.h`) at the OP5 cutover. The two are never mixed in one frame.

Layout 8 (OP8.1, 2026-12-15) replaces layout 7. Closure extensions replace the glint variant. A closure carries up to two
extensions, the glint (built-in kind 0) or a registered extension kind (16-31). A record lists them in an extension
table (section 4.4) when one is not a glint or a closure has two. Registered closure kinds store records of 16 or 32 B (8 B too since 2026-12-24: a kind's size is its own, so no version changed).
A record without the table has layout 7's bytes; only the version field differs.

The GPU twin of layout 8 is `surfaceRecord.hlsli` (OP8.1b): `MaterialsEncodeSurface` and `MaterialsDecodeSurface` write and
read the table, the extension payloads and 32-byte records bit for bit as the CPU (`MaterialsSurfaceGpuTests`, part
`registered`). Its sizes come from the generated limits (`MaterialsKinds/slabRegisteredKinds.hlsli`):
`SLAB_REGISTERED_RECORD_WORDS` and `SLAB_EXTENSION_SLOTS` x `SLAB_EXTENSION_SLOT_UNITS`. With no registered extension kind
the table and the general extension path compile out, and a closure holds the glint's 16-byte slot alone.

OP9 (to OP9.8, 2026-12-16) changed no storage layout: `kRecordLayoutVersion` is still 8. The typed Fresnel and Frame
extensions of OP9.5b (`THIN_FILM`, `ANISOTROPY`) are registered extension kinds stored as section 5.6 says, and the
anisotropy direction is in its payload, not the basis table (Materials_Cutover.md W125).

Layout 9 (OP10.4, 2026-12-18) adds one header bit to layout 8: bit 24, set when some closure carries an Interior extension
(`INTERIOR`, id 29, section 5.6), so the interior passes can find those pixels without decoding records. Nothing else moved:
a pixel without an interior has layout 8's bytes and bits, only the version field differs.

Layout 10 (OP10.6, 2026-12-18) adds header bit 25, set when some closure carries a `SUBSURFACE` extension (id 31, section
5.6), so the subsurface passes (OP10.7, OP10.8) can find those pixels without decoding records. Nothing else moved.

Layout 12 (2026-12-23) adds header bit 26, set when some closure carries a `DIFFUSE_TRANSMISSION` or `SPECULAR_TRANSMISSION`
extension (ids 30 and 17, section 5.6): light from behind the surface reaches the viewer. Ray traced sun shadows trace a pixel that
faces away from the sun only with this bit; an interior alone does not transmit. Nothing else moved.

Layout 13 (2026-12-24) adds a layered pixel's **layer scales** to its record, after the extra bases (section 5.7): the
interreflection between a cover and what lies beneath it, which every lighting pass computed again though it depends on the material
alone. Nothing else changed; a record without a Layer has none.

Layout 11 (OP10.8, 2026-12-19; D149) lets a **simple subsurface** pixel stay simple: one Slab closure that is simple but for
exactly one extension, `SUBSURFACE` (an Interior, which surface lighting skips). Its header is a simple pixel's with bits 24
and 25 set; it stores a record offset and a 4-word record, the `SUBSURFACE` unit with the slot's strength in word 0's bits 26-31,
as a complex record stores it (section 5.6). Lighting classifies it simple (`MaterialsClassifyHeader` looks at bit 12 first), so
the subsurface material shades in the simple class instead of the general one; the subsurface passes read the unit from the
record (`formSurface.hlsli` `FormSurfaceSubsurfaceOf`). Every other pixel is bit-identical to layout 10's but for the version.

## 1. What a covered pixel stores

| Part | Where | Who has it |
|---|---|---|
| Guide targets | V1 targets, formats unchanged | Every covered pixel |
| Header | `br.surface.slab-header`, R32_UInt | Every covered pixel. 0 is background. |
| Record offset | `materials.surface.record-offset`, R32_UInt (new) | Complex pixels, and simple subsurface pixels (layout 11) |
| Record | `materials.surface.record-pool`, a structured buffer of uint (new) | Complex pixels, and simple subsurface pixels' 4 words (layout 11) |

A **simple** pixel stores exactly what it stores today: the guide targets and the header. A **complex** pixel adds 4 B
of offset and its record. A **domain** pixel (a contributor's own BSDF) stores the guide targets and the header. A
contributor whose material program is not one simple slab writes a complex pixel like evaluation does (OP8.4, section 4.1).

Retired at layout 7: Payload0 and Payload1 (the coat), `br.surface.slab-fuzz`, `br.surface.slab-glint` and
`materials.surface.slab-ext`. Their contents move into the record. The material table lookup for EON sigma
(`LoadOpenPBRMaterialInfo(...).baseDiffuseRoughness`) also goes: the guide's `Emissive.a` carries it (section 2).

## 2. Guide targets (OD6)

### 2.1 Formats and meanings

The formats are today's. The module owns the meanings. Every reader that is not the closure lighting (SSR, AO, the
denoisers, the upscaler, history reads) reads only these.

| Target | Format | Channels | Meaning |
|---|---|---|---|
| BaseColorOpacity | R8G8B8A8_UNorm | rgb, a | Guide diffuse albedo (linear). Coverage `C` as the coverage output wrote it. |
| NormalRoughness | R16G16B16A16_Float | xyz, w | **Basis 0**: the guide normal (unit, world space). Guide perceptual roughness. |
| SpecularAo | R8G8B8A8_UNorm | rgb, a | `sqrt(F0)` of the guide specular (BF-21). Root occlusion. |
| Emissive | R16G16B16A16_Float | rgb, a | Root emission, folded at the sample's `V` (normal form N8). **Guide EON diffuse roughness** (new in layout 7; was 0 and unread). |
| Motion, Identity, Records | unchanged | | unchanged |

### 2.2 The projection

The guide of any surface is computed from its form after the fit, with weights normalized to the root (section 4.3).
Fuzz closures are left out of every guide quantity (a fuzz lies on the interface beneath it, as today).

- **Base closures** are the non-Fuzz closures that lie in no `Layer`'s top.
- **Top-interface closures** are the non-Fuzz closures that lie beneath no `Layer` whose top holds a non-Fuzz closure.
- Diffuse albedo, F0 and EON sigma: the base closures' values, weighted by their area weights `w_i`. A medium closure's
  diffuse albedo is 0.
- Normal: the normal of the top-interface closure with the largest `w_i` (ties: the first in preorder). This is basis 0.
- Roughness: `(Σ w_i r_i⁴ / Σ w_i)^(1/4)` over the top-interface closures (α² averaged, as the fit merges).
- With no top-interface closure (only fuzz): closure 0's normal and roughness 1.

On today's surfaces this gives today's meanings (layout 2, D6): a coated pixel shows the coat's normal and roughness and
the base's colours; a fuzz pixel shows the interface beneath the fuzz. `SlabRecordTests` checks it on a fuzz over a coat
over a base.

A pixel whose record does not fit the pool stores its **simple projection**: these guide values under a simple pixel's header
(section 2.3) and no record (`MaterialsEncodeTree` with `hasRecord` false).

### 2.3 The simple pixel

A pixel is **simple** when its form, after the fit and the root normalization, is:

- exactly one closure, of kind `Slab`;
- with `F90 = saturate(50 F0)` per channel (`SlabF90FromF0`, within 1e-6);
- with no extension (no glint, no registered extension), except one lone `SUBSURFACE` (layout 11: the record holds its unit);
- isotropic (layout 8 has no tangent; anisotropy is an extension, `ANISOTROPY` since OP9.5b, so the rule above already
  excludes it).

Anything else is allowed: coloured F0 (a specular tint folds into F0), any diffuse roughness (it is in `Emissive.a`), any
emission, any normal. A medium flag does not matter: a lone medium slab has no diffuse lobe, and its transmittance only
matters to forward consumers, which do not read storage.

Its closure is read from the guide targets alone: diffuse = BaseColorOpacity.rgb, F0 = SpecularAo.rgb², F90 =
`saturate(50 F0)`, roughness = NormalRoughness.w, EON sigma = Emissive.a, normal = NormalRoughness.xyz, weight 1.

Why this restriction:

- Today's targets hold no F90 and no specular tint beyond F0. Every slab today derives F90 from F0
  (`slabLighting.hlsli`), so every pixel that is simple today stays simple.
- Today's targets hold no diffuse roughness either; lighting reads it from the material's OpenPBR row through the
  identity record. The overhaul removes that row, and `Emissive.a` was written 0 and read by nobody. So it carries EON
  sigma at no byte cost.
- A program whose closure has a connected F90 is never simple. The compiler decides this statically; the CPU encoder
  tests the values.

A simple pixel's texels are bit-identical to what `materialSurfaceWrite.hlsli` writes today, except `Emissive.a`.
`SlabRecordTests` checks this on 2000 random closures.

## 3. Header (R32_UInt)

| Bits | Field | Notes |
|---|---|---|
| 0-3 | layout version | 12. 0 with all other bits 0 is background. |
| 4-6 | closure count `n` | 0-4 (0 only for domain pixels). Layout 8 stores at most 4 closures. |
| 7-9 | cover count | Closures that lie in some `Layer`'s top (OD5's "covers"). |
| 10-11 | extra bases | Bases stored in the record beyond basis 0, 0-3. |
| 12 | simple | One Slab closure in the guide targets; no record, no offset (layout 11: a simple subsurface pixel, bits 24 and 25 set, has a 4-word record with its `SUBSURFACE` unit). |
| 13 | domain | A contributor's own BSDF lights the pixel (layout 5's meaning). |
| 14 | overlay | Composed at run time; the record has the budget cap's size. Informational. |
| 15 | state sum | Some node inside a top (the top's root included) has `f < 1`. Clear: N5's product form is exact for every closure. |
| 16 | kind: Slab closure | Any closure of kind Slab. |
| 17 | kind: Fuzz closure | |
| 18 | kind: registered closure | Any closure of kind 16-31. |
| 19 | extensions | Any closure carries an extension of any kind, a glint included (layout 7's glint bit). Both encoders set it from the closures' extension lists, as the payloads' extension bits. A pixel without it can be decoded and lit by code compiled without extensions (`MATERIALS_RECORD_EXTENSIONS 0`, D176). |
| 20 | cover: dielectric | A medium closure lies in a top. |
| 21 | cover: fuzz | A Fuzz closure lies in a top. |
| 22 | cover: opaque | An opaque closure lies in a top (it transmits nothing). |
| 23 | extension table | The record lists its extensions in a table word (section 4.4): some extension is not a glint, or a closure carries two. |
| 24 | interior | Some closure carries an Interior extension (section 5.6; layout 9, OP10.4). Both encoders set it from the extension table. |
| 25 | subsurface | Some closure carries a `SUBSURFACE` extension (section 5.6; layout 10, OP10.6). Both encoders set it from the extension table. Bit 24 is set with it. |
| 26 | transmission | Some closure carries a `DIFFUSE_TRANSMISSION` or `SPECULAR_TRANSMISSION` extension (section 5.6; layout 12). Both encoders set it from the extension table. Bit 24 is set with it. |
| 27-30 | reserved | 0. |
| 31 | written | As today. |

A simple slab's header is `0x8001101D` (layout 13).

**Classification** (plan §6.3), per pixel, from the header alone:

| Class | Rule |
|---|---|
| background | header 0 |
| domain | bit 13 |
| simple | bit 12 |
| small | `n ≤ 2` |
| general | everything else |

A tile's class is the largest of its pixels'. Within small, bit 19 selects the lighting permutation of the deferred pixel
lists: clear, the permutation without the extension code; set, one with it (one closure and two closures have their own).
Registered kinds and extension tables stay in small.

## 4. Record

### 4.1 Addressing (OD4)

A record is a whole number of 32-bit words. Records live in blocks of 32, word-major: word `k` of the 32 records of a
block is one contiguous run of 32 words.

- A program's record size `R` (words) is a compile-time constant. An overlay pixel's is the budget cap's.
- A bin's base `B` (in words) is a byte-weighted exclusive scan over the bins of `ceil(count / 32) · 32 · R`. It is a
  multiple of 32, so blocks are aligned.
- The record of the pixel at index `i` in its bin has offset `O = B + (i & ~31) · R + (i & 31)`. The offset target
  holds `O`.
- **Word `k` of the record is at pool word `O + 32 k`.** A reader needs only `O`; it never needs `R`.
- A contributor in the tail region allocates one block per wave with one atomic; the same formula holds with `i` its
  lane. Built in OP8.4: `MaterialsWriteSurfaceForm` (`materialSurfaceWriteForm.hlsli`, through
  `surfaceRecordAllocation.hlsli`) adds the wave's complex pixels' words to the record cursor's word 0 after the
  classification reset it, as the compose pass does; `Plugins/ExampleContributor`'s coated variant is the first user.

`SlabRecordTests` checks the formula on bins of sizes 1 to 100 and record sizes 1 to 24 words: every word has its own
address inside its bin, and word `k` of neighbouring records is adjacent.

### 4.2 Order

| Part | Words |
|---|---|
| Shape word | 1 |
| Fraction words | `n − 1`, one per split in preorder |
| Closure payloads | per closure in preorder, at its kind's size (section 5) |
| Extra bases | header bits 10-11, 1 word each |
| Layer scales | 0 to 23 words by the shape word (section 5.7) |
| Extensions | header bit 23 clear: one glint payload (4 words) per closure whose payload has the extension bit, in closure order. Bit 23 set: the table word (section 4.4), then each listed extension's payload, `4 · Units()` words, in table order. |

So the structure is `n` words, and the record is `n + Σ payload + extra bases + 4 · Σ units (+ 1 with the table) + layer scales` words.
A reader knows each part's position after reading the shape word, the closure payloads' first words and the table.

### 4.3 Structure

**Canonical order.** Closures and splits are numbered in preorder of the surface tree: a split before its side 0, side 0
before side 1. The encoder reorders the form so; the decoder returns that order.

**Root normalization.** Weights are stored relative to the root. A deferred pixel is opaque: the coverage output has
already decided it, and BaseColorOpacity.a carries `C`. So the stored root has weight 1 and the decoded form lights as
the original divided by the root's own weight (N4 is linear in the weights and its probabilities use only fractions).

**Shape word.**

| Bits | Field |
|---|---|
| 0-9 | Tree code, preorder, read from bit 0. A split is `1` then its kind bit (0 `Mix`, 1 `Layer`). A closure is `0`. `n` closures take `3n − 2` bits. Unused bits are 0. |
| 10-29 | Closure `i`'s kind id at bits `10 + 5i`, 5 bits (built-in 0-15, registered 16-31). |
| 30-31 | Reserved, 0. |

Paths are not stored: they follow from the tree code. The split count is always `n − 1`, because pruning (N3) removes
every split with an empty side.

**Fraction words.** Word `1 + s` holds split `s`'s two children's presence fractions `f`: side 0 in bits 0-15, side 1 in
bits 16-31, unorm16. A child's `f` is its area weight over the split's. At a `Mix` the encoder keeps
`q0 + q1 ≤ 65535`. Weights follow as products: `w(node) = Π f` along its path. This also gives every split's weight,
which N4 needs.

### 4.4 Extension table (1 word)

Present when header bit 23 is set. The encoder sets it exactly when some extension is not a glint or some closure carries
two. Without it, the record is layout 7's.

| Bits | Field |
|---|---|
| 0-2 | entry count, 1-4 (`kRecordMaxExtensions`) |
| `3 + 7e` … `9 + 7e` | entry `e`: closure index in bits 0-1, extension kind id in bits 2-6 |

Entries are in closure order, and within a closure in its extension order: the glint first, then the extension nodes over
it, inner first (MaterialGraph.h `ClosureExtensions`). A closure carries at most `kMaxExtensionsPerClosure` = 2, of
distinct kinds; a record at most 4. No extension sits on a Fuzz closure: it has no specular lobe, and every interface
(Distribution, Fresnel, Frame) modulates that lobe (OP9.5b), and an Interior extension (OP10.4) is the medium beneath a Slab
closure's transmission. The encoder
rejects anything else; the fit reduces it first.

## 5. Payloads

Covers have no payload. A cover is the interface of its closure (normal form §2): a medium Slab closure in a top is a
dielectric cover, a Fuzz closure a fuzz cover, an opaque closure a cover that transmits nothing.

### 5.1 Slab closure (4 words, 16 B)

| Word | Bits | Field | Encoding |
|---|---|---|---|
| 0 | 0-29 | Opaque: diffuse albedo rgb. Medium: `T(1)` rgb, the medium's normal-incidence transmittance over the closure's crossing distance. | Opaque: 10-bit unorm of `sqrt(c)` per channel. Medium: 10-bit linear unorm. r bits 0-9, g 10-19, b 20-29. |
| 0 | 30 | medium | |
| 0 | 31 | extended: the closure carries an extension (section 4.2) | |
| 1 | 0-29 | F0 rgb | 10-bit unorm of `sqrt(F0)` |
| 1 | 30-31 | basis index (0 = guide normal, 1-3 = extra bases in order) | |
| 2 | 0-29 | F90 rgb | 10-bit linear unorm |
| 2 | 30-31 | reserved, 0 | |
| 3 | 0-15 | perceptual roughness | unorm16 |
| 3 | 16-31 | Opaque: EON sigma. Medium: cover darkening (1 = physical; the only value the form makes). | unorm16 |

A medium closure has no diffuse lobe, so its diffuse fields carry its cover's data. Storing `T(1)` rather than the
medium and the crossing distance is exact for lighting: N4 uses only `T(1)` (normal form §2, "cover leaf"). The decoder
returns a medium of transmittance `T(1)` over distance 1, crossed over 1 when the closure is in a top.

### 5.2 Fuzz closure (2 words, 8 B)

| Word | Bits | Field | Encoding |
|---|---|---|---|
| 0 | 0-29 | colour rgb | 10-bit unorm of `sqrt(c)` |
| 0 | 30 | reserved, 0 (a fuzz is never a medium) | |
| 0 | 31 | extended: the closure carries an extension; 0 for a fuzz, which carries none (section 4.4) | |
| 1 | 0-15 | fuzz roughness | unorm16 |
| 1 | 16-17 | basis index | |
| 1 | 18-31 | reserved, 0 | |

### 5.3 Registered closure kind (6, 8 or 12 words, 24, 32 or 48 B)

A Slab payload (the base the kind is built from, `ClosureKindModel::FromBase`; its word 0 bit 31 is the extended bit),
then the kind's record (`EncodeRecord`), `RecordWords()` words (2, 4 or 8), unchanged. A material program's record is
encoded on the GPU by the kind's HLSL `EncodeRecord` (`SlabRegisteredClosureKindEncodeRecord`, in the kernel), bit for bit
as the CPU's, into `MaterialsClosure.record` and, for an 8-word record, `record1`. The kind id is in the shape word; the
record size is the registered kind's, so a reader looks it up by id (`SlabRegisteredClosureKindRecordWords`).

A kind may have more inputs (at most 8 floats) than its record has words: it packs them. `THIN_MEDIUM` does: its seven inputs are a 3 x 10-bit
albedo and a 3 x 10-bit optical thickness, 8 B (32 B of floats until 2026-12-24). A film over a slab is now 48 B, not 72, so medium keeps
both. Bit 31 of the first word is free in a thin sheet's record (`kThinSheetAloneBit`).

### 5.4 Extra basis (1 word, 4 B)

The octahedral encoding of the unit normal (`OctEncode`, as `slabStorage.hlsli`), x in bits 0-15 and y in bits 16-31,
snorm16 (`round(v · 32767)`).

### 5.5 Glint extension (4 words, 16 B)

`EncodeGlint` (`SlabGlint.h`) unchanged, plus the glint strength `s` (Materials_Fit.md §2: `S' = 1 + s(S − 1)`) as a
6-bit unorm in word 1 bits 26-31, which `EncodeGlint` leaves free. `s = 1` is the full glint.

### 5.6 Registered extension (4 or 8 words, 16 or 32 B)

`ExtensionKindModel::Encode` of the extension node's parameters, `4 · Units()` words (Units 1 or 2), with the strength `s`
as a 6-bit unorm in word 0 bits 26-31, which `Encode` must leave 0. The GPU decodes the payload with the kind's
`PayloadOf`, after clearing those bits. A material program encodes the words with the kind's HLSL `Encode`
(`SlabRegisteredExtensionKindEncode`, in the kernel), bit for bit as the CPU's; the form holds them in its extension slots
(`extensionWords`, `extensionStrength`), slot k the closure's k-th extension in storage order.

**INTERIOR (id 29, 1 unit, OP10.4).** The medium beneath its closure (`SlabCore` `SurfaceInterior`,
`slabExtensionInterior.hlsli`). Eight parameters in four words: word 0 bit 0 thin-walled, bits 1-16 the anisotropy g as
`round(32767 g) + 32767`, bits 17-25 0 (26-31 the strength); words 1-3 six 16-bit coefficient codes, low half first:
σ_a r, σ_a g | σ_a b, σ_s r | σ_s g, σ_s b (1/m). A code is bits 15-30 of the coefficient's float, rounded
(`(bits + 0x4000) >> 15`), so CPU and GPU write the same words in integer arithmetic; decoding is `asfloat(code << 15)`,
0.2% relative, up to 1e12. The strength scales both coefficients (`ScaledInterior`). One unit, not two: an extension slot is
the widest registered kind's units, so a 32-byte interior would double every closure's extension words in lighting
(Materials_Cutover.md W177).

**DIFFUSE_TRANSMISSION (id 30, 1 unit, OP10.5).** A thin-walled interior whose medium scatters diffusely: weight t of its
closure's diffuse goes through the surface with colour c (`SlabCore` `DiffuseTransmissionExtension`,
`slabExtensionDiffuseTransmission.hlsli`). Word 0 bits 0-25 0 (26-31 the strength); word 1 the weight as a unorm16 (bits 0-15);
word 2 the colour clamped to [0, 1], ten bits a channel, red low (`round(1023 c)`); word 3 0. The strength scales the weight
and the colour's product (`ScaledInterior`). Its Interior bit sets header bit 24 like `INTERIOR`'s. Lighting folds it into
the Slab closure before anything reads the closure (`MaterialsLightingPrepare`; the CPU's `SlabSurfaceModel`): the diffuse
albedo times 1 - t, and the transmission albedo rho_t = t c in the closure's p2.w as three 8-bit codes of sqrt(rho_t), red low,
an integer-valued float (`SlabPackTransmission`; 0 is none). p2.w is unused in storage: the fold happens after decoding, so
no stored layout changes.

**SUBSURFACE (id 31, 1 unit, OP10.6).** A volumetric subsurface medium (`SlabCore` `SubsurfaceExtension`,
`slabExtensionSubsurface.hlsli`), stored as `INTERIOR`'s words (thin-walled 0) with its weight w in word 0 bits 17-25 as a
unorm9 (`round(511 w)`). The parameters are OpenPBR's: `weight`, `color` (the multiple-scattering albedo A), `radius` (the
mean free path, scene units) and `anisotropy` g; `Encode` converts them to the medium by OpenPBR §3.1.2, on the CPU and in
HLSL bit for bit: s the stable root of van de Hulst's 0.139 s^2 - (1.139 + 1.17 A) s + (1 - A) = 0, the single-scattering
albedo alpha = (1 - s^2) / (1 - g s^2) (the similarity relation), sigma_t = 1 / max(radius, 1e-5), sigma_s = alpha sigma_t,
sigma_a = sigma_t - sigma_s. The strength scales the weight (`ScaledInterior`). It sets header bits 24 and 25. Raster reads no
word of it (the fallback is in the base colour, Language Reference §1.10); the path tracer decodes the medium and walks it.

### 5.7 Layer scales

Only in a record that has a Layer. Each scale is a diffuse word, then a specular word:
`g / (1 + g)` per channel in 10 bits (red low), so no scale is too large and one near 1 is within 0.2%. `g` is what a present cover does
to the light of a closure beneath it on top of its two crossings (`SlabCompose.h` `CoverInterreflection`), by which covers are present
(normal form N4). The scales, in order:

| Closures | Shape | Scales |
|---|---|---|
| 2 | Layer | closure 0 over 1 |
| 3 | no Layer puts closure 1 over 2 | 0 over 1; 0 over 2 |
| 3 | a Layer puts closure 1 over 2 | 0 over 1 (with 2 beneath 1 at its fraction); 0 over 2 alone; 1 over 2; 0 over 2 with 1 between |
| 4 | any | one word, then a factor per state (below) |

**Four closures** have too many shapes to name each scale, so their record has the whole factor of each state. The first word is the
probability that no cover is present over closures 1, 2 and 3 (10-bit unorm each, closure 1 low; 1 for a closure under no Layer). Then,
for closure 1, 2, 3 in turn and for each set of its possible covers that is not empty (as a bit mask, ascending), a diffuse and a
specular word: the set's probability times every present cover's `g`, encoded as a scale is. That is 7 words with one cover over the
other three, and at most 15 with two covers and 23 with three. With one cover the encoder has a closed form, since a closure beneath it
is alone there; a program's file says so where it is the only case (`mp_<key>_FORM_SINGLE_COVER`).

A scale the shape has no state for is written and not used. The encoder computes them (`surfaceLayerScales.hlsli`; CPU:
`NormalFormModel::LayerScale`, `StateFactor`), after it takes the share an Interior extension transmits from its closure's diffuse albedo, and the shaders
that light stored pixels read them (`MATERIALS_STORED_LAYER_SCALES`). A
budget's byte cap does not count them (`FitCounts::scaleBytes`): they change no plan. A record's size does, at the most a pixel of the
form can have (`RecordLayerScaleBound`).

## 6. Precision bounds

Rounded to nearest. "Bound" is the analytic bound; `SlabRecordTests` checks every field against it over 2000 simple and
3000 complex random surfaces (each with a Mix, a Layer, a medium or fuzz top, random normals, registered kinds of 16 and 32 B and
glints, registered extensions of one and two units, with and without the table), and records the worst value. Ratios are error over the bound at that value.

| Field | Encoding | Bound | Worst measured |
|---|---|---|---|
| Simple diffuse albedo | unorm8 | 1/510 | at the bound |
| Simple F0 | unorm8 of `sqrt` | `2√F0 / 510 + 1/510²` (F0 = 0.04 is exact) | at the bound |
| Simple roughness, EON sigma | half | 2^-11 relative | 0.97 of it |
| Simple normal, basis 0 | half xyz, renormalized | 1e-3 rad | 3.7e-4 rad |
| Emission | half | 2^-11 relative | 0.97 of it |
| Record diffuse albedo, F0, fuzz colour | 10-bit unorm of `sqrt` | `2√c / 2046 + 1/2046²` (F0 = 0.04: 2.0e-4, 0.49%) | at the bound |
| Record cover `T(1)`, F90 | 10-bit linear unorm | 1/2046 = 4.9e-4 | at the bound |
| Record roughness, EON sigma, fuzz roughness | unorm16 | 1/131070 = 7.6e-6 | at the bound |
| Presence fraction | unorm16 | 7.6e-6 | |
| Closure weight | product of fractions | depth × 7.6e-6, plus 1.5e-5 at a clamped Mix | 0.39 of it |
| Extra basis normal | octahedral snorm16 | 1e-4 rad | 6.4e-5 rad |
| Glint fraction, blend, strength | 11 bits, unorm8, unorm6 | 1/4096, 1/510, 1/126 | at the bound |
| Registered kind record, kinds, shape, paths, flags | bits | exact | exact |

Against today's layout 6: the record's F0 is four times finer than the guide's `sqrt` unorm8 (0.05: 0.44% against
1.75%), but more than ten times coarser than layout 6's half cover F0 (0.04: 0.49% against 0.04%). The cover's `T(1)` is as fine as
layout 6's half near 1 (4.9e-4). Roughness is finer than half everywhere above 0.03.

**Lighting.** Each fixture is flattened, encoded, decoded, and both forms are lit by `NormalFormModel` (N4) over 210 light
and view pairs, mirror directions included. The error is `max |a − b| / max(|b|, 1e-3)`. The test requires 1%.

| Fixture | Closures | Covers | Record bytes | Class | Error |
|---|---|---|---|---|---|
| single slab | 1 | 0 | 0 | simple | 0.0030 |
| single slab, F90 0.6 | 1 | 0 | 20 | small | 0.0029 |
| coat over slab | 2 | 1 | 40 | small | 0.0041 |
| Mix(dielectric, metal) | 2 | 0 | 40 | small | 0.0022 |
| Layer(Mix(W(fuzz), coat), slab) | 3 | 2 | 52 | general | 0.0039 |
| three-way Mix | 3 | 0 | 60 | general | 0.0016 |
| Layer(coat, Mix(white, dark metal)) | 3 | 1 | 60 | general | 0.0022 |
| Layer(Layer(c1, c2), slab) | 3 | 2 | 60 | general | 0.0039 |
| Layer(Mix(Layer(c1, c2), c3), slab) | 4 | 3 | 80 | general | 0.0039 |
| Layer(Weight(coat, 0.35), slab) | 2 | 1 | 40 | small | 0.0021 |
| Layer(varnish, Layer(W(decal, 0.5), wood)) | 3 | 2 | 60 | general | 0.0025 |
| Layer(W(fuzz), Layer(coat, Mix(a, b))) | 4 | 2 | 72 | general | 0.0039 |
| Weight(Layer(coat, slab), 0.4) at the root | 2 | 1 | 40 | small | 0.0022 |

The worst rows are coats: their F0 of 0.04 rounds by 0.49% in `sqrt` unorm10, and the mirror direction is almost all
coat reflection. (The fixtures use one normal; normals do not enter `NormalFormModel`.)

## 7. Budget arithmetic (§16 item 17) and OD5

Record bytes = `4n` (structure) + 16 per Slab closure + 8 per Fuzz + 16 + 8, 16 or 32 per registered kind (its record) + 4
per extra basis + 16 per unit per extension (a glint is one unit) + 4 for the extension table when it is present (an
extension that is not a glint, or a closure with two). A complex pixel adds 4 B of offset. The header is not part of the record (it is the existing header target).
A layered record has 8, 16 or 32 B of layer scales besides
(section 5.7), which the table below and the budgets leave out.
This replaces Materials_Fit.md §8's provisional model (4 B header, 16 B per closure, 2 B per split, 1 B path per closure).

| Budget | Shape | Record bytes |
|---|---|---|
| any | simple: one Slab, derived F90, no extension | 0 |
| 1/0 | one Slab, free F90 | 20 |
| 1/0 | one Slab + glint | 36 |
| 1/0 | one registered kind | 36 |
| 1/0 | worst: registered kind + glint | 52 |
| 2/1 | fuzz over slab | 32 |
| 2/1 | `THIN_MEDIUM` film over slab | 48 |
| 2/1 | Mix(slab, slab), one normal | 40 |
| 2/1 | coat over slab, two normals (today's coat keeps the geometric normal) | 44 |
| 2/1 | coat over slab + glint | 60 |
| 2/1 | worst: 2 registered, 1 extra basis, 2 glints | 108 |
| 4/2 | coat over Mix(a, b), two normals | 64 |
| 4/2 | fuzz over coat over Mix(a, b), two normals | 76 |
| 4/2 | four Slabs, one normal | 80 |
| 4/2 | four Slabs, two normals | 84 |
| 4/2 | four Slabs, four normals (four terrain layers, each with its normal map) | 92 |
| 4/2 | four Slabs, two normals, one glint | 100 |
| 4/2 | worst built-in: four Slabs, four normals, four glints | 156 |
| 4/2 | four registered, four normals, four glints | 220 |
| 1/0 | one Slab + a one-unit registered extension (table) | 40 |
| 1/0 | one 32 B registered kind + glint + a two-unit extension | 104 |
| 4/2 | worst: four 32 B registered kinds, four normals, four two-unit extensions | 352 |

The plan's worry (item 17) was 96 B for 4 closures and 2 covers before any fixed part. Covers cost nothing here, because
a cover is its closure's interface. So 4 closures cost 80 B with one normal.

**OD5, recommended:**

| Setting | Closures / covers | Record cap | What it holds without a fit |
|---|---|---|---|
| High | 4 / 2 | **96 B** | Any 4 built-in closures with up to 4 normals (92), or with 1 normal and a glint (96). Four blended terrain layers with their own normal maps. |
| Medium | 2 / 1 | **96 B** (48 until 2026-12-24) | Any two closures with one extension. Its cost cap, not its bytes, limits it (Materials_Fit.md section 8). |
| Low | 1 / 0 (`SurfaceLite`) | **36 B** | One slab with a glint, or one registered kind. |

Why not 80 B at high: today's coat keeps the geometric normal while the base is normal-mapped, so any coated 4-closure
surface needs 84 B, and four terrain layers with their own normal maps need 92 B. Both would be fitted at "high". The
cost of 16 more bytes falls only on pixels that use them, and on overlay pixels (which take the cap): at the measured
slope (80 B on all of SaveLab's covered pixels: +0.25 ms deferred), 16 B on every covered pixel is about 0.05 ms.

The closure and cover numbers stay (Materials_Fit.md §8 supports them).

**The fit and the byte cap.** The fit's `reduces` counts bytes with this formula. When closures are at 1 and the record is
still over the cap (or holds more than 4 extensions), two shape-only operations remain, in this order: drop a closure's
last extension (a Distribution extension goes to strength 0, the smooth lobe), then `ToSlab` a registered kind. So every cap of at least 20 B is reachable, and a cap of 36 B keeps a glint
or a registered kind at low.

**Per-pixel totals.** A simple pixel writes what it writes today (about 43.8 B in SaveLab, storage spike §2). A complex
pixel adds 4 B of offset and its record. A coated pixel today writes 16 B of payloads; at layout 7 it writes 4 + 44 =
48 B (two normals), so coats cost 32 B more per pixel than today. SaveLab has no coats.

## 8. Decisions and why

1. **The record is self-contained.** It holds every closure, closure 0 included. The guide targets are a projection, not
   closure 0. Only basis 0 (the guide normal), emission, occlusion and coverage come from the guide. Why: a guide that
   doubled as closure 0 cannot also be a projection of a Mix, and run-time composition would have to special-case it.
   Cost: one closure more than a "closure 0 in the guide" scheme on complex pixels (16 B).
2. **No cover payloads.** Normal form N2: a cover is its closure's interface. A medium closure's `T(1)` lives in its
   unused diffuse field. Why: the plan counted 16 B per cover; this saves all of it.
3. **The tree code replaces paths.** `3n − 2` bits for the whole split table and every path, against the normal form's
   suggestion of 2-bit split indices and side bits per step (up to 36 bits for 4 closures).
4. **Presence fractions, not absolute weights.** N4 reads `f`; absolute weights lose relative precision deep in the tree.
   unorm16 keeps every weight within 4e-5.
5. **Basis 0 is the guide normal.** The usual surface has one normal and pays no basis bytes. Two normals (a coat over a
   mapped base) cost 4 B.
6. **EON sigma in `Emissive.a`.** It frees the simple pixel from the material row without a byte. Contributors write 0
   there today, which reads as sigma 0.
7. **Root normalization.** Deferred pixels are opaque; coverage goes to BaseColorOpacity.a and the coverage output.
8. **Colour encodings.** Albedo, F0 and fuzz colour in `sqrt` space (dark values keep relative precision); `T(1)` and
   F90 linear (they sit near 1, where `sqrt` is coarser).
9. **At most 4 closures (layouts 7 and 8).** One shape word holds the tree code and four kinds. A budget above 4 needs a second
   shape word and a layout bump.

## 9. Changes to the overhaul plan

The coordinator folds these in.

- **§6.2, guide targets.** "Size as today (36 B)" stands. Add: `Emissive.a` carries the guide EON sigma; basis 0 is
  NormalRoughness.xyz; the projection rule of §2.2 here.
- **§6.2, header.** Replace the bullet with section 3's table (counts, kinds-present bits 16-22, flags simple, domain,
  overlay, state sum; layout version 7).
- **§6.2, simple pixel.** "One isotropic Slab closure with no cover" becomes section 2.3's rule: one Slab closure, F90
  derived from F0, no variant. Today's targets hold neither F90 nor diffuse roughness; F90 is a restriction, diffuse
  roughness moves into `Emissive.a`.
- **§6.2, record.** "Closures then covers, each kind id + payload" becomes: structure (shape word and fractions), closure
  payloads, extra bases, variants. Covers have no payload. The `Slab` closure is 16 B, the dielectric cover 0 B. The
  offset target holds the word address of word 0; word `k` is at `O + 32k`.
- **§6.2.** Payload0, Payload1, SlabFuzz, SlabGlint and SlabExt are retired at the cutover. SARP's V1 contract loses the
  payload profile `SLAB_CLOSURE` (OD6 follow-up for SARP).
- **§6.3.** The small class is every complex pixel of at most two closures (since 2026-12-23; it had excluded registered kinds and extension tables, D176).
- **§6.4 / Materials_Fit.md §4 and §8.** The fit's byte model is section 7's formula. Add the two last-resort shape
  operations (drop variant, `ToSlab` of a registered kind).
- **OD5.** 4 closures, 2 covers, 96 B at high; 2, 1, 96 B at medium (48 until 2026-12-24); `SurfaceLite` (1, 0) with 36 B at low.
- **§16 items 7 and 17.** Settled by this document.
- **§14.** Add: coated pixels cost 32 B more than today (section 7). Mitigation if it shows in a coat-heavy scene: the
  compact interface payload below.

## 10. Open

- The GPU twin is done: layout 7's in OP4, layout 8's in OP8.1b (`surfaceRecord.hlsli`, `MaterialsSurfaceGpuTests`). The
  CPU code stays the reference for it.
- A compact `Slab` interface payload (8 B: `T(1)`, scalar F0 and F90, roughness) for medium closures whose F0 and F90 are
  grey. It would bring a coat over a base from 44 B to 36 B. Not measured; it needs a feature bit in the shape word's
  reserved bits.
- Coat darkening: the field exists (section 5.1), but the normal form has no darkening, so it is always 1.
- Registered cover kinds are their closure kind's role (`ClosureKindModel::CoverModel`), so they store nothing; a
  registered closure kind in a top sets bit 20 (medium) or 22 (opaque), the built-in hint, not its own cover kind.
- Fresnel and Frame extensions are registered and dispatched since OP9.5b; they store
  as section 5.6, with no layout change.
- A tile's lighting permutation reads which registered extension kinds a tile holds only from its records' tables; a
  per-tile kind mask is not stored.
- Tangents in the basis table: a basis is a normal only. `ANISOTROPY` keeps its world-space direction in its extension
  payload (a 32-bit octahedral code, Materials_Cutover.md W125); a tangent in the basis table needs a layout change.
- More than 4 closures (a second shape word).
- Per-closure occlusion (normal form N7) would need a field; there is none.
