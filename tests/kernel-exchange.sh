#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Run the same Linux exchange as BOOT, with this candidate package.
set -euo pipefail
export LC_ALL=C
out=$(mktemp -d)
trap 'if ! mountpoint -q "$out/media/mnt"; then rm -rf -- "$out"; fi' EXIT
id=$1
module=$2
test -f "$module" && test ! -L "$module"
mkdir "$out/$id"
cp "$module" "$out/$id/"
sha256sum "$module"
common=$PWD/exchange-headers/include
cd exchange-boot
exchange=$PWD
cc -std=c11 -O2 -Wall -Wextra -Werror -I"$common" tests/released_media.c -o "$out/create" -ldl
cc -std=c11 -O2 -Wall -Wextra -Werror -I"$common" -fno-tree-loop-distribute-patterns \
    tests/common_v2_media_test.c src/core/common_v2_{elf,module,memory}.c -o "$out/check"
bash tests/native/prepare.sh "$out" "$id"
# Retain only the metadata needed to diagnose a refused clean checkpoint.
cp --sparse=always "$out/media/provider.img" "$out/before.img"
if bash tests/native/linux.sh "$out" "$id" provider; then
    test -s "$out/media/provider-back.img"
    cd "$out/media"
    "$out/create" --exchange provider.img "$module" "$id" 4096 wide.img \
        /PROOF.BIN driver.bin /NEW.BIN created.bin
    "$out/check" "$module" "$id" wide.img driver.bin /PROOF.BIN 4096
    "$out/check" "$module" "$id" wide.img keep.bin /KEEP.BIN 4096
    "$out/check" "$module" "$id" wide.img created.bin /NEW.BIN 4096
    xfs_repair -n -f wide.img
    # Only disposable, unmounted copies are damaged here. A refusal must
    # leave the entire seeded destination unchanged.
    for damage in replica unmount; do
        cp --sparse=always provider.img "$damage.img"
        python3 - "$damage" <<'PY'
import sys
from struct import unpack_from
kind = sys.argv[1]
with open(kind + ".img", "r+b") as disk:
    header = disk.read(512)
    block = unpack_from(">I", header, 4)[0]
    ag = unpack_from(">I", header, 84)[0]
    assert block == 4096
    if kind == "replica":
        # A wrong free inode count in just one secondary superblock.
        disk.seek(ag * block + 136)
        disk.write((62).to_bytes(8, "big"))
    else:
        base = unpack_from(">Q", header, 48)[0] * block
        length = unpack_from(">I", header, 96)[0] * block
        assert length == 64 * 1024**2
        disk.seek(base)
        log = disk.read(length)
        candidates = []
        for pos in range(0, length, 512):
            if log[pos:pos+4] == bytes.fromhex("feedbabe") and unpack_from(">I", log, pos+40)[0]:
                lsn = unpack_from(">Q", log, pos+16)[0]
                assert (lsn & 0xffffffff) * 512 == pos
                candidates.append((lsn, pos))
        lsn, pos = max(candidates)
        assert lsn > 1 << 32
        size = unpack_from(">I", log, pos+320)[0]
        flag = (pos + ((size+32767)//32768)*512 + 9) % length
        assert log[flag] == 0x20
        disk.seek(base + flag)
        disk.write(b"\\x00")
PY
        if "$out/create" --exchange "$damage.img" "$module" "$id" 512 "$damage-back.img" \
              /PROOF.BIN driver.bin /NEW.BIN created.bin > "$damage.log" 2>&1; then
            echo "::error::Accepted $damage corruption"
            exit 1
        fi
        cat "$damage.log"
        grep -Eq 'FAILED:mount:-(3|8):0' "$damage.log"
        cmp "$damage.img" "$damage-back.img"
        echo "KERNEL_DAMAGE_REFUSAL_PASS $id $damage"
    done
    rmdir mnt
    cd "$exchange"
    if ! bash tests/native/linux.sh "$out" "$id" native; then
        # A failed test keeps its status. Show only allocation metadata
        # from these generated disks to identify any changed mkfs layout.
        python3 - "$out/media/native.img" <<'PY'
import sys
from struct import unpack_from
with open(sys.argv[1], "rb") as disk:
    sb = disk.read(512)
    size = unpack_from(">I", sb, 84)[0]
    for a in range(4):
        disk.seek(a * size * 4096)
        for i in range(7):
            block = disk.read(4096)
            words = [f"{off}:{block[off:off+4].hex()}" for off in range(0,4096,4)
                     if block[off:off+4] != bytes(4) and
                     not (i == 0 and (1064 <= off < 1320 or 1600 <= off < 2048)
                          and block[off:off+4] == b"\\xff"*4)]
            print("AG", a, "block", i, *words[:136])
PY
        exit 1
    fi
    cd "$out/media"
    "$out/create" --exchange native.img "$module" "$id" 4096 extended.img \
        /PROOF.BIN driver.bin /NEW.BIN created.bin
    for pair in PROOF:driver KEEP:keep NEW:created; do
        "$out/check" "$module" "$id" extended.img "${pair#*:}.bin" "/${pair%:*}.BIN" 4096
    done
    xfs_repair -n -f extended.img
    # Wrong owner but valid checksum. Merely validating the root's
    # checksum and the free space indices cannot detect this change.
    cp --sparse=always native.img wrong-owner.img
    python3 - <<'PY'
from struct import unpack_from, pack_into

def crc32c(block):
    value = 0xffffffff
    for b in block:
        value ^= b
        for _ in range(8):
            value = (value >> 1) ^ (0x82f63b78 if value & 1 else 0)
    return value ^ 0xffffffff

with open("native.img", "rb") as src, open("extended.img", "rb") as dst:
    for f in (src, dst):
        sb = f.read(512)
        assert unpack_from(">Q", sb, 56)[0] == 128
        assert unpack_from(">II", sb, 212) == (15, 11)
        f.seek(132 * 512)
    before = src.read(512)
    assert before == dst.read(512)
    at = (unpack_from(">Q", before, 184)[0] >> 21) * 4096
    size = unpack_from(">Q", before, 56)[0]
    assert 0 < size < 65536
    src.seek(at)
    dst.seek(at)
    assert src.read(size) == dst.read(size) == open("keep.bin", "rb").read()

with open("wrong-owner.img", "r+b") as disk:
    disk.seek(5 * 4096)
    tree = bytearray(disk.read(4096))
    assert tree[:4] == b"RMB3"
    saved = unpack_from("<I", tree, 52)[0]
    pack_into("<I", tree, 52, 0)
    assert crc32c(tree) == saved
    count = unpack_from(">H", tree, 6)[0]
    i = next(i for i in range(56, 56 + 24 * count, 24) if unpack_from(">Q", tree, i+8)[0] == 131)
    pack_into(">Q", tree, i+8, 132)
    pack_into("<I", tree, 52, crc32c(tree))
    disk.seek(5 * 4096)
    disk.write(tree)
PY
    if "$out/create" --exchange wrong-owner.img "$module" "$id" 512 refused.img \
            /PROOF.BIN driver.bin /NEW.BIN created.bin > refusal.log 2>&1; then
        echo "::error::Accepted a contradictory reverse map"
        exit 1
    fi
    grep -Eq 'FAILED:mount:-(3|8):0' refusal.log
    cmp wrong-owner.img refused.img
    echo "XFS5 independent mkfs, preserved neighbour and reverse owner refusal PASS"
    exit 0
fi
if mountpoint -q "$out/media/mnt"; then exit 1; fi
python3 - "$out/before.img" "$out/media/provider.img" <<'PY'
import sys
from struct import unpack_from
with open(sys.argv[1], "rb") as original, open(sys.argv[2], "rb") as changed:
    header = original.read(512)
    block = unpack_from(">I", header, 4)[0]
    agsize, count = unpack_from(">II", header, 84)
    assert block == 4096 and count == 4
    for group in range(count):
        for index in range(4):
            pos = (group * agsize + index) * block
            original.seek(pos)
            changed.seek(pos)
            a, b = original.read(block), changed.read(block)
            if a == b:
                continue
            diff = [f"{n}:{a[n:n+4].hex()}>{b[n:n+4].hex()}"
                    for n in range(0, block, 4) if a[n:n+4] != b[n:n+4]]
            print("Allocation group", group, "block", index, "words", len(diff), *diff[:64])
    for inode in (64, 67, 68):
        changed.seek(inode * 512)
        print("Inode", inode, changed.read(232).hex())
PY
exit 1
