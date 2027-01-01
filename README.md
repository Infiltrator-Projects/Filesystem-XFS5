# Filesystem-XFS5

## Offline engineering handbook

The [XFS version 5 handbook](docs/XFS.pdf) explores **Allocation groups with metadata CRCs**. Its 41 pages include a worked image, annotated source, field tables, I/O traces, recovery exercises and a linked index.

The lab pins the provider source at [c843da2cac85](https://github.com/Infiltrator-Projects/Filesystem-XFS5/tree/c843da2cac858b15acacd4be244e9dc2ce109226). It exercises the stated geometry. The project’s qualification limits still apply.

Save the original PDF and extract the attached `workshop.zip`. With the Linux development tools listed in the lab, run these commands from the checkout root using a fresh study directory.

```sh
mkdir study
pdfdetach -save 1 -o study/workshop.zip docs/XFS.pdf
cd study
unzip -q workshop.zip
sh run.sh
python3 construct.py empty
python3 construct.py example
cmp example.img specimen.img
```

The Python constructors use the recorded sector placements for this example. The separate compiled exercise calculates the layout through the formatter. Both work on new regular files without network access. See `START.txt` and `ORIGIN` in the attachment for prerequisites and source revisions.

## Mandatory original operating-system compatibility

**Modern implementation; original filesystem behaviour; complete native compatibility.** This is a binding engineering requirement for this provider, not a claim that qualification is already complete.

- The authoritative target is the original on-disk format and the original operating system(s) for each supported historical version and variant. Use original specifications, manuals, reference implementations and observed original-system behaviour; a modern driver or utility is an independent oracle, not a substitute for the original system.
- Media created or modified by the Common V2 provider must be recognised and usable by the original system, and original-system media must be usable by the provider. Verify bidirectional creation, reading, writing, modification, remounting and native checking/repair wherever applicable. For non-file formats, apply the equivalent native lifecycle and semantics.
- Preserve native signatures, structures, allocation rules, metadata, names, limits, feature flags, ordering, recovery semantics and variant boundaries. Implement every applicable original feature; do not invent unsupported features or silently substitute another format. Default to the original-compatible profile; later legitimate native variants must be explicitly selected where necessary.
- Better algorithms, caching, memory management, indexing, allocation and defragmentation are encouraged only when their externally observable behaviour and resulting media remain fully compatible. No private on-disk journals, reserved-field markers, proprietary extensions or modernised format semantics. Do not consume reserved space contrary to original rules.
- The production implementation remains the canonical Common V2 shared object; no kernel VFS/FUSE, external formatter or alternate production engine may substitute for it. External implementations may be used as independent test oracles only.
- Qualification must include original-system interoperability on genuine hardware or an authentic original OS running in emulation/virtualisation, including both media origins, native limits and variants, and applicable native recovery/maintenance. Record OS/version, geometry, exact source revision, operations, evidence and limitations. Modern-tool exchange, internal tests, packaging, and publication are separate evidence; none alone establishes original-system parity. Never weaken tests or report unsupported operations as successful.
- Treat any discovered incompatibility as a defect, even after a stable release. Keep implementation completion, original-system interoperability and release status distinct; explicitly record unverified scope and do not claim full compatibility before it is demonstrated.


> The deployed `xfs` / `XFS.so` identity handles CRC-enabled XFS version 5. Version 4 belongs to [Filesystem-XFS4](https://github.com/Infiltrator-Projects/Filesystem-XFS4). The two providers share a disk signature and select by the version field. Tests check that XFS5 declines real XFS4 images at both host sector sizes without altering the media.

## 1. Purpose and format scope

XFS v5, with native allocation-group structures. This repository owns the format-specific implementation of `XFS.so` for InfiltratorOS.

## 2. On-disk architecture and invariants

Validate superblock geometry, v5 CRC32C, internal log state and inode allocation through the inode B+tree. Shortform and data directories, direct extents and bmap trees govern mapping. Sparse and unwritten ranges must not expose stale media contents. Reject unsupported log formats; ordinary XFS file data has no native checksum.

## 3. Common V2 implementation and capabilities

Common V2 declares probe, mount, stat, list and read. The hosted v5 provider also offers format, integrity checking, regular file creation and writing, extent mapping and offline relocation. The editor requires one of the supported clean four-group layouts, a shortform root, a single inode chunk and direct extents. A larger directory, a full tree leaf or insufficient disjoint space can prevent an edit. It reconstructs both free-space trees, verifies the inode bitmap and requires a clean internal format log. It marks the primary superblock as needing repair before changing live metadata. An interrupted publication can require offline repair. The embedded reader uses the same namespace implementation. Qualification includes 4Kn transfers and contradictory geometry with recomputed metadata checksums. The canonical entry point is `infiltrator_filesystem_api_v2`. Consumers must negotiate the actual profile and operation masks and use bounded, partition-relative host I/O. A source-level callback does not by itself establish that every format variant or host profile is qualified.

## 4. Integrity, mutation, allocation and recovery

External logs, realtime volumes, ASCII case-insensitive lookup, symlink traversal and journal replay are outside the documented reader scope. General writable namespace and relocation on other layouts remain separate qualifications. For destructive operations, require the applicable exclusive writable host, durability contract and format-specific validation. Never silently substitute a kernel or FUSE driver or treat a rejected or unavailable operation as success. Preserve original disk-format semantics; relocation and recovery are separate from ordinary file I/O.

## 5. Build, installation and release

The target installation is `/System/Libraries/Filesystems/XFS 5.so` and `/System/Resources/Manuals/Filesystems/XFS 5.pdf`. The project release policy is a portable amd64 DEB and a CPU-native source-first RUN, with GitHub's automatic source archive; do not treat this policy statement as verification of the current installer payload. The release workflow is the authoritative executable build and package specification. Historical adapters and test artifacts are not additional production filesystem authorities.

## 6. Qualification and limitations

[Recorded qualification workflow](https://github.com/Infiltrator-Projects/Filesystem-XFS/actions/runs/45520161633) · [Current workflows](https://github.com/Infiltrator-Projects/Filesystem-XFS/actions?query=branch%3Amain). A successful workflow establishes the tested scope only, not complete original-format parity, physical-media crash safety, or production BOOT/kernel integration. Use disposable images for destructive qualification.

## 7. Technical references and provenance

- [Provider implementation](module/xfs_v2_probe.c)
- [Native design or source provenance](native/filesystems/xfs/DESIGN.md)
- [Migration and source history](MIGRATION_STATUS.md)
- [Earlier compact edition drawing source](docs/XFS.pdfstreams) and [PDF](docs/XFS.pdf)
- [Project philosophy](docs/PHILOSOPHY.md)
- [Common ABI](https://github.com/Infiltrator-Projects/Libraries)

The original-format reference and historical migration notes describe different evidence from the current production provider. When descriptions disagree, the current exported descriptor, implementation, executable tests and exact-revision release evidence take precedence.

The [engineering reference](docs/XFS-TECHNICAL-REFERENCE.md) adds field-level original-format guidance. The earlier manual is retained as a historical appendix in the PDF.

The offline writer supports regular-file rename, truncate and removal within the supported update profile. Release qualification exercises these operations on both installed builds with 512-byte and 4096-byte logical sectors.

## Clean Linux unmounts

The offline writer accepts a clean Linux unmount on provider-created XFS5 volumes within the four-group, shortform-root profile. It verifies the last unmount record, compares all three backup superblocks, and checks the active counters against file extents and both free-space trees. All v5 checksums and metadata log sequence numbers are checked before comparing allocation records. A regular file can have an empty extent-format attribute fork. Nonempty attributes, replay and general updates to arbitrary mkfs.xfs images are outside this profile.

The release check uses disposable images, Linux file creation, an offline replacement and a second Linux mount. It also tests a 4 KiB host transfer, xfs_repair in read-only mode and write refusal on damaged copies.

## Offline inode identity

Within the single inode chunk, shortform directory entries can refer to live regular files in any slot order. Removing a file leaves surviving inode numbers and generations intact. A new file can reuse the freed slot. The writer checks for duplicate references, verifies the free mask against the inode tree and limits inline extent records to the data fork when an empty attribute fork is present. This does not add support for additional inode chunks or nonempty attribute forks.

## Linux-created XFS5 volumes

The additional writable profile uses a single complete inode chunk at inode 128, four equal allocation groups, 4 KiB blocks and a clean 64 MiB internal log at AG 2 block 7. It supports big timestamps and the one-level inode, free inode, reverse mapping, refcount and free-space trees used by the tested Linux formatter. Each allocation is independently checked against the file extents and the reverse map before editing. Updates preserve the format flags and the six freelist blocks in each group.

The refcount tree must be empty. Shared extents, missing parts of an inode chunk, nonempty attribute forks, additional tree levels, log replay and automatic repair of an interrupted reverse-map publication remain unsupported. The release job tests an independent Linux format, Linux writes, offline changes, a second mount, 4 KiB BOOT reads and rejection of a checksum-correct reverse map with conflicting ownership.
