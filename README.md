# Filesystem-XFS5

## Mandatory original operating-system compatibility

**Modern implementation; original filesystem behaviour; complete native compatibility.** This is a binding engineering requirement for this provider, not a claim that qualification is already complete.

- The authoritative target is the original on-disk format and the original operating system(s) for each supported historical version and variant. Use original specifications, manuals, reference implementations and observed original-system behaviour; a modern driver or utility is an independent oracle, not a substitute for the original system.
- Media created or modified by the Common V2 provider must be recognised and usable by the original system, and original-system media must be usable by the provider. Verify bidirectional creation, reading, writing, modification, remounting and native checking/repair wherever applicable. For non-file formats, apply the equivalent native lifecycle and semantics.
- Preserve native signatures, structures, allocation rules, metadata, names, limits, feature flags, ordering, recovery semantics and variant boundaries. Implement every applicable original feature; do not invent unsupported features or silently substitute another format. Default to the original-compatible profile; later legitimate native variants must be explicitly selected where necessary.
- Better algorithms, caching, memory management, indexing, allocation and defragmentation are encouraged only when their externally observable behaviour and resulting media remain fully compatible. No private on-disk journals, reserved-field markers, proprietary extensions or modernised format semantics. Do not consume reserved space contrary to original rules.
- The production implementation remains the canonical Common V2 shared object; no kernel VFS/FUSE, external formatter or alternate production engine may substitute for it. External implementations may be used as independent test oracles only.
- Qualification must include original-system interoperability on genuine hardware or an authentic original OS running in emulation/virtualisation, including both media origins, native limits and variants, and applicable native recovery/maintenance. Record OS/version, geometry, exact source revision, operations, evidence and limitations. Modern-tool exchange, internal tests, packaging, and publication are separate evidence; none alone establishes original-system parity. Never weaken tests or report unsupported operations as successful.
- Treat any discovered incompatibility as a defect, even after a stable release. Keep implementation completion, original-system interoperability and release status distinct; explicitly record unverified scope and do not claim full compatibility before it is demonstrated.


> **Current repository boundary — XFS version 5.** The intended independent provider owns the CRC-enabled v5 on-disk metadata format, including native geometry and supported v5 feature combinations. Non-CRC version 4 belongs to [Filesystem-XFS4](https://github.com/Infiltrator-Projects/Filesystem-XFS4). The existing native source still contains combined v4/v5 recognition and reader logic with legacy `xfs` / `XFS.so` identity. Code, package, provider identity and consumer integration separation remain outstanding; the combined implementation and earlier qualification records do not establish completion of an independent v5 provider. References below to v4 and old artifact names are retained as source history and comparative format guidance.

## 1. Purpose and format scope

XFS v4 and v5, with native allocation-group structures. This repository owns the format-specific implementation of `XFS.so` for InfiltratorOS.

## 2. On-disk architecture and invariants

Validate superblock geometry, v5 CRC32C, internal log state and inode allocation through the inode B+tree. Shortform and data directories, direct extents and bmap trees govern mapping. Sparse and unwritten ranges must not expose stale media contents. Reject unsupported log formats; ordinary XFS file data has no native checksum.

## 3. Common V2 implementation and capabilities

Common V2 declares probe, mount, stat, list and read. The hosted v5 provider also offers format, integrity checking, regular file creation and writing, extent mapping and offline relocation. The editor requires the formatter's clean four-group layout, a shortform root, a single inode chunk and direct extents. A larger directory, a full tree leaf or insufficient disjoint space can prevent an edit. It reconstructs both free-space trees, verifies the inode bitmap and requires a clean internal format log. It marks the primary superblock as needing repair before changing live metadata. An interrupted publication can require offline repair. The embedded reader uses the same namespace implementation. Qualification includes 4Kn transfers and contradictory geometry with recomputed metadata checksums. The canonical entry point is `infiltrator_filesystem_api_v2`. Consumers must negotiate the actual profile and operation masks and use bounded, partition-relative host I/O. A source-level callback does not by itself establish that every format variant or host profile is qualified.

## 4. Integrity, mutation, allocation and recovery

External logs, realtime volumes, ASCII case-insensitive lookup, symlink traversal and journal replay are outside the documented reader scope. General writable namespace and relocation on other layouts remain separate qualifications. For destructive operations, require the applicable exclusive writable host, durability contract and format-specific validation. Never silently substitute a kernel or FUSE driver or treat a rejected or unavailable operation as success. Preserve original disk-format semantics; relocation and recovery are separate from ordinary file I/O.

## 5. Build, installation and release

The target installation is `/System/Filesystems/XFS.so` and `/System/Resources/Documentation/Filesystem-XFS.pdf`. The project release policy is a portable amd64 DEB and a CPU-native source-first RUN, with GitHub's automatic source archive; do not treat this policy statement as verification of the current installer payload. The release workflow is the authoritative executable build and package specification. Historical adapters and test artifacts are not additional production filesystem authorities.

## 6. Qualification and limitations

[Recorded qualification workflow](https://github.com/Infiltrator-Projects/Filesystem-XFS/actions/runs/45520161633) · [Current workflows](https://github.com/Infiltrator-Projects/Filesystem-XFS/actions?query=branch%3Amain). A successful workflow establishes the tested scope only, not complete original-format parity, physical-media crash safety, or production BOOT/kernel integration. Use disposable images for destructive qualification.

## 7. Technical references and provenance

- [Provider implementation](module/xfs_v2_probe.c)
- [Native design or source provenance](native/filesystems/xfs/DESIGN.md)
- [Migration and source history](MIGRATION_STATUS.md)
- [Original-format reference source](docs/XFS.pdfstreams) and [PDF](docs/XFS.pdf)
- [Project philosophy](docs/PHILOSOPHY.md)
- [Common ABI](https://github.com/Infiltrator-Projects/Libraries)

The original-format reference and historical migration notes describe different evidence from the current production provider. When descriptions disagree, the current exported descriptor, implementation, executable tests and exact-revision release evidence take precedence.

The [engineering reference](docs/XFS-TECHNICAL-REFERENCE.md) adds field-level original-format guidance. The earlier manual is retained as a historical appendix in the PDF.

The offline writer supports regular-file rename, truncate and removal within the supported update profile. Release qualification exercises these operations on both installed builds with 512-byte and 4096-byte logical sectors.
