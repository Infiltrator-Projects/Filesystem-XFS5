# Engineering Philosophy

> **Current repository boundary — XFS version 5.** The intended independent provider owns the CRC-enabled v5 on-disk metadata format, including native geometry and supported v5 feature combinations. Non-CRC version 4 belongs to [Filesystem-XFS4](https://github.com/Infiltrator-Projects/Filesystem-XFS4). The existing native source still contains combined v4/v5 recognition and reader logic with legacy `xfs` / `XFS.so` identity. Code, package, provider identity and consumer integration separation remain outstanding; the combined implementation and earlier qualification records do not establish completion of an independent v5 provider. References below to v4 and old artifact names are retained as source history and comparative format guidance.

Filesystem-XFS5 adopts the [Infiltrator Engineering Philosophy](https://github.com/Infiltrator-Projects/Libraries/blob/main/docs/PHILOSOPHY.md) as its governing standard. These are engineering acceptance criteria, not a claim that all operations are implemented or qualified.

## Ownership and ABI

The intended independent provider owns XFS v5 on-disk format semantics. Common owns the [V2 filesystem ABI and host services](https://github.com/Infiltrator-Projects/Libraries/blob/main/docs/FILESYSTEM_COMMON_ABI_V2.md); BOOT, Kernel and applications consume that contract. The production filesystem module must use Common V2 exclusively. Do not introduce FUSE, duplicate format policy in consumers, or advertise operations that have not been qualified. Hosted and freestanding execution profiles require independent validation.

## Integrity and failure

Validate media geometry, feature flags, offsets, lengths, arithmetic and allocation metadata before trusting them. Bound all I/O to the supplied volume. Document ownership, locking, on-disk invariants and unsupported feature combinations. Mutations require explicit preconditions, ordering, durability, interruption and recovery semantics; unsupported or unsafe operations must refuse without modifying media. Read-only operations must leave the image unchanged.

## Evidence and craftsmanship

Use representative real images and malformed fixtures, independent format references and failure-injection tests appropriate to each advertised operation. Qualify the exact packaged module and its ABI; distinguish probe, read, write, recovery, defragmentation and boot qualification. Preserve postgraduate-level reasoning in source comments and documentation. A passing compile or an ABI descriptor alone is not proof of data integrity or bootability.
