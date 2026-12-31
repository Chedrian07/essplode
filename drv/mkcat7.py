#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Build the unsigned Windows 7 driver catalog (sfkm7.cat).

Usage:
    python3 drv/mkcat7.py OUTDIR file...
    python3 drv/mkcat7.py --selftest [OUTDIR file...]

The output is OUTDIR/sfkm7.cat: a DER-encoded PKCS#7 SignedData whose content
is a Certificate Trust List (CTL).  Each file gets one CTL member with its
SHA-1 hash:

  * PE files (.sys, .dll) use the Authenticode PE image hash: the checksum
    field, the security directory entry and the certificate table are
    skipped.
  * Other files (the .inf) are hashed as a whole.

No external modules, tools or downloads are used: ASN.1 DER is encoded and
decoded here by hand.  The catalog is unsigned; cd7.sh signs it with
osslsigncode.
"""

import hashlib
import os
import struct
import sys
import tempfile
from datetime import datetime, timezone

# Object identifiers (dotted decimal, decoded/encoded as needed).
OID_SIGNED_DATA = "1.2.840.113549.1.7.2"
OID_SHA1 = "1.3.14.3.2.26"
OID_MS_CTL = "1.3.6.1.4.1.311.10.1"
OID_CATALOG_LIST = "1.3.6.1.4.1.311.12.1.1"
OID_CATALOG_VERSION1 = "1.3.6.1.4.1.311.12.1.2"  # catalog version 1 (MS_CATALOG_LIST_MEMBER): Windows 7 cannot read version 2
OID_CAT_NAMEVALUE = "1.3.6.1.4.1.311.12.2.1"
OID_CAT_MEMBER_ATTR = "1.3.6.1.4.1.311.12.2.2"  # CAT_MEMBERINFO: SEQUENCE { subject GUID as BMPString, INTEGER 512 }
GUID_PE = "{C689AAB8-8E78-11D0-8C47-00C04FC295EE}"
GUID_FLAT = "{DE351A42-8E59-11D0-8C47-00C04FC295EE}"
OID_SPC_INDIRECT_DATA = "1.3.6.1.4.1.311.2.1.4"
OID_SPC_PE_IMAGE_DATA = "1.3.6.1.4.1.311.2.1.15"
OID_SPC_CAB_DATA = "1.3.6.1.4.1.311.2.1.25"

VISTA = os.environ.get("VISTA")  # VISTA=1: the Windows Vista package
CATALOG_NAME = "sfkm6.cat" if VISTA else "sfkm7.cat"
OS_ATTR = "2:6.0" if VISTA else "2:6.1"  # Windows Vista or 7,
ATTR_FLAGS_PLAIN = 0x10010001     # CATATTR1=0x10010001 / plain UTF-16LE value

# Catalog member kind (internal): stored as the subject GUID of CAT_MEMBERINFO.
MEMBER_PE = 0x80
MEMBER_FLAT = 0x82


# ---------------------------------------------------------------------------
# Minimal ASN.1 DER encoder (definite lengths, DER ordering for SET OF)
# ---------------------------------------------------------------------------

def der_length(n):
    """Encode a DER length field."""
    if n < 0x80:
        return bytes([n])
    raw = n.to_bytes((n.bit_length() + 7) // 8, "big")
    return bytes([0x80 | len(raw)]) + raw


def der_tlv(tag, content):
    """Encode one DER tag-length-value triple."""
    return bytes([tag]) + der_length(len(content)) + content


def der_integer(n):
    """Encode a non-negative INTEGER with minimal two's-complement bytes."""
    if n == 0:
        raw = b"\x00"
    else:
        raw = n.to_bytes((n.bit_length() + 7) // 8, "big")
        if raw[0] & 0x80:
            raw = b"\x00" + raw
    return der_tlv(0x02, raw)


def der_oid(dotted):
    """Encode an OBJECT IDENTIFIER (first two arcs combined, base-128 rest)."""
    arcs = [int(x) for x in dotted.split(".")]
    out = bytearray([40 * arcs[0] + arcs[1]])
    for arc in arcs[2:]:
        groups = [arc & 0x7F]
        arc >>= 7
        while arc:
            groups.append(0x80 | (arc & 0x7F))
            arc >>= 7
        out.extend(reversed(groups))
    return der_tlv(0x06, bytes(out))


def der_octet_string(data):
    return der_tlv(0x04, data)


def der_null():
    return b"\x05\x00"


def der_sequence(items):
    """items is an iterable of already-encoded DER elements."""
    return der_tlv(0x30, b"".join(items))


def der_set(items):
    """DER SET OF: elements are sorted by their complete encodings."""
    return der_tlv(0x31, b"".join(sorted(items)))


def der_bit_string(data, unused=0):
    return der_tlv(0x03, bytes([unused]) + data)


def der_utctime(when):
    return der_tlv(0x17, when.strftime("%y%m%d%H%M%SZ").encode("ascii"))


def der_bmp_string(text):
    # BMPString is UTF-16BE without a byte-order mark.
    return der_tlv(0x1E, text.encode("utf-16-be"))


# ---------------------------------------------------------------------------
# File hashing
# ---------------------------------------------------------------------------

def pe_image_hash(data):
    """Return the SHA-1 Authenticode image hash of a PE32 or PE32+ file.

    The hashed bytes are everything except:
      * the 4-byte OptionalHeader.CheckSum field,
      * the 8-byte DataDirectory[IMAGE_DIRECTORY_ENTRY_SECURITY] entry,
      * the attribute certificate table (the Authenticode signature itself).
    An unsigned PE (no certificate table) is padded with zeroes to an 8-byte
    boundary, as Windows and osslsigncode do.
    """
    if len(data) < 64 or data[:2] != b"MZ":
        raise ValueError("not a PE file")
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if pe_off + 24 > len(data) or data[pe_off:pe_off + 4] != b"PE\x00\x00":
        raise ValueError("not a PE file (missing PE signature)")
    magic = struct.unpack_from("<H", data, pe_off + 24)[0]
    if magic == 0x20B:
        pe32plus = 1
    elif magic == 0x10B:
        pe32plus = 0
    else:
        raise ValueError("unknown PE optional header magic 0x%04x" % magic)

    opt = pe_off + 24
    # CheckSum is at OptionalHeader offset 64 (both PE32 and PE32+).
    checksum_off = opt + 64
    # DataDirectory starts at offset 96 (PE32) or 112 (PE32+); the security
    # directory is entry 4, each entry being 8 bytes.
    security_dir_off = opt + (112 if pe32plus else 96) + 4 * 8
    nrva_off = opt + (108 if pe32plus else 92)
    if security_dir_off + 8 > len(data):
        raise ValueError("PE optional header too short")
    if struct.unpack_from("<I", data, nrva_off)[0] < 5:
        raise ValueError("PE file has no security directory entry")

    sig_off, sig_len = struct.unpack_from("<II", data, security_dir_off)
    # Skip a certificate table only if it lies after the headers and within
    # the file.  Otherwise Windows treats the file as having no signature.
    if not (sig_off and sig_len and sig_off + sig_len <= len(data)
            and sig_off >= security_dir_off + 8):
        sig_off = 0

    h = hashlib.sha1()
    h.update(data[:checksum_off])                       # DOS + PE + opt up to CheckSum
    h.update(data[checksum_off + 4:security_dir_off])   # skip CheckSum
    h.update(data[security_dir_off + 8:sig_off or len(data)])  # skip security entry
    if not sig_off:
        remainder = len(data) % 8
        if remainder:
            h.update(b"\x00" * (8 - remainder))
    return h.digest()


def is_pe_file(data, path):
    """True if this is a PE image; malformed PE-looking files are errors."""
    if len(data) >= 2 and data[:2] == b"MZ":
        return True
    if os.path.splitext(path)[1].lower() in (".sys", ".dll", ".exe", ".ocx",
                                             ".cpl", ".drv"):
        raise ValueError("%s: expected a PE image but no MZ header found" % path)
    return False


def file_digest(path):
    """Return (kind, sha1_digest, basename) for a catalog member file."""
    with open(path, "rb") as f:
        data = f.read()
    ext = os.path.splitext(path)[1].lower()
    # The INF is always a flat file, even in the unlikely case it starts MZ.
    if ext != ".inf" and is_pe_file(data, path):
        try:
            digest = pe_image_hash(data)
        except ValueError as exc:
            raise ValueError("%s: %s" % (path, exc))
        return MEMBER_PE, digest, os.path.basename(path)
    return MEMBER_FLAT, hashlib.sha1(data).digest(), os.path.basename(path)


# ---------------------------------------------------------------------------
# Catalog content construction
# ---------------------------------------------------------------------------

def cat_namevalue(tag, flags, value_bytes):
    """CAT_NAMEVALUE payload: SEQUENCE { BMPString tag, INTEGER flags, OCTET STRING }."""
    return der_sequence([
        der_bmp_string(tag),
        der_integer(flags),
        der_octet_string(value_bytes),
    ])


def make_catalog(members, when):
    """Build the unsigned PKCS#7 SignedData catalog.

    members: list of (member_kind, sha1_bytes, basename).
    when: timezone-aware datetime for the CTL thisUpdate field.
    """
    # Deterministic 16-byte CTL list identifier derived from the members.
    seed = hashlib.sha1()
    seed.update(b"mkcat7")
    for kind, digest, name in sorted(members, key=lambda m: (m[2], m[0], m[1])):
        seed.update(bytes([kind]))
        seed.update(digest)
        seed.update(name.encode("utf-8"))
        seed.update(b"\x00")
    list_identifier = seed.digest()[:16]

    ctl_entries = []
    for kind, digest, name in members:
        is_pe = (kind == MEMBER_PE)

        # Member attribute: file type (PE image or flat file).
        attr_type = der_sequence([
            der_oid(OID_CAT_MEMBER_ATTR),
            der_set([der_sequence([der_tlv(0x1E, (GUID_PE if is_pe else GUID_FLAT).encode("utf-16-be")), der_integer(512)])]),
        ])

        # Member attribute: CAT_NAMEVALUE with tag "File" and the UTF-16LE name.
        name_payload = cat_namevalue(
            "File", ATTR_FLAGS_PLAIN, name.encode("utf-16-le") + b"\x00\x00")
        attr_name = der_sequence([
            der_oid(OID_CAT_NAMEVALUE),
            der_set([name_payload]),
        ])

        # Member attribute: SPC_INDIRECT_DATA carrying the same SHA-1 hash.
        if is_pe:
            # SpcPeImageData: flags BIT STRING 05 a0 and the obsolete file link
            # [0] { [2] { [0] "<<<Obsolete>>>" } }, as makecat emits.
            spc_data = der_sequence([
                der_oid(OID_SPC_PE_IMAGE_DATA),
                der_sequence([
                    der_bit_string(b"\xa0", 5),   # 0x05 = 5 unused bits, bits 101
                    der_tlv(0xA0, der_tlv(0xA2, der_tlv(0x80, "<<<Obsolete>>>".encode("utf-16-be")))),
                ]),
            ])
        else:
            # SPC_CAB_DATA / generic flat data: [2] { [0] "<<<Obsolete>>>" }, as makecat emits.
            spc_data = der_sequence([
                der_oid(OID_SPC_CAB_DATA),
                der_tlv(0xA2, der_tlv(0x80, "<<<Obsolete>>>".encode("utf-16-be"))),
            ])

        digest_info = der_sequence([
            der_sequence([der_oid(OID_SHA1), der_null()]),
            der_octet_string(digest),
        ])
        indirect_data = der_sequence([spc_data, digest_info])
        attr_digest = der_sequence([
            der_oid(OID_SPC_INDIRECT_DATA),
            der_set([indirect_data]),
        ])

        entry = der_sequence([
            der_octet_string(digest.hex().upper().encode("utf-16-le") + b"\x00\x00"),  # version 1 tags a member with its hash in hex, UTF-16 with its NUL (Authenticode lookups need it)
            der_set([attr_type, attr_name, attr_digest]),
        ])
        ctl_entries.append((digest.hex().upper(), entry))

    # Catalog attribute OSAttr "2:6.1", stored as a CTL extension whose value
    # is an OCTET STRING wrapping the DER CatNameValueContent.
    osa_payload = cat_namevalue(
        "OSAttr", ATTR_FLAGS_PLAIN,
        OS_ATTR.encode("utf-16-le") + b"\x00\x00",
    )
    osa_extension = der_sequence([
        der_oid(OID_CAT_NAMEVALUE),
        der_octet_string(osa_payload),
    ])
    ctl_extensions = der_tlv(0xA0, der_sequence([osa_extension]))

    ctl = der_sequence([
        der_sequence([der_oid(OID_CATALOG_LIST)]),
        der_octet_string(list_identifier),
        der_utctime(when),
        der_sequence([der_oid(OID_CATALOG_VERSION1), der_null()]),
        der_sequence([e for _, e in sorted(ctl_entries)]),  # sorted by tag, as makecat writes them: Windows looks members up by tag
        ctl_extensions,
    ])

    content_info = der_sequence([
        der_oid(OID_MS_CTL),
        der_tlv(0xA0, ctl),
    ])

    # Unsigned SignedData: PKCS#7 v1, no digest algorithms, no signers.
    signed_data = der_sequence([
        der_integer(1),
        der_set([]),
        content_info,
        der_set([]),
    ])

    return der_sequence([
        der_oid(OID_SIGNED_DATA),
        der_tlv(0xA0, signed_data),
    ])


def build_catalog_for_files(paths, when=None):
    if not paths:
        raise ValueError("no input files given")
    if when is None:
        epoch = os.environ.get("SOURCE_DATE_EPOCH")
        if epoch is not None:
            when = datetime.fromtimestamp(int(epoch), timezone.utc)
        else:
            when = datetime.now(timezone.utc)
    members = [file_digest(p) for p in paths]
    names = [m[2].lower() for m in members]
    if len(set(names)) != len(names):
        raise ValueError("duplicate catalog member names")
    return make_catalog(members, when)


def write_catalog(outdir, paths, when=None):
    os.makedirs(outdir, exist_ok=True)
    blob = build_catalog_for_files(paths, when)
    path = os.path.join(outdir, CATALOG_NAME)
    tmp = path + ".tmp"
    with open(tmp, "wb") as f:
        f.write(blob)
    os.replace(tmp, path)
    return path, blob


# ---------------------------------------------------------------------------
# Self-test: independent DER parser and catalog verification
# ---------------------------------------------------------------------------

class DerParser:
    """Parse complete DER sequences while retaining raw TLV bytes."""

    def __init__(self, data):
        self.data = data

    def node(self, pos):
        tag = self.data[pos]
        p = pos + 1
        first = self.data[p]
        p += 1
        if first < 0x80:
            length = first
        else:
            n = first & 0x7F
            if n == 0:
                raise ValueError("indefinite length not allowed in DER")
            if p + n > len(self.data):
                raise ValueError("truncated DER length")
            length = int.from_bytes(self.data[p:p + n], "big")
            p += n
            if length < 0x80:
                raise ValueError("non-minimal DER length")
        end = p + length
        if end > len(self.data):
            raise ValueError("truncated DER element")
        node = ParsedNode(tag, self.data[pos:end], self.data[p:end])
        if tag & 0x20:
            q = p
            while q < end:
                child = self.node(q)
                node.children.append(child)
                q += len(child.raw)
            if q != end:
                raise ValueError("constructed element length mismatch")
        return node


class ParsedNode:
    def __init__(self, tag, raw, content):
        self.tag = tag
        self.raw = raw
        self.content = content
        self.children = []


def parse_der(data):
    parser = DerParser(data)
    root = parser.node(0)
    if len(root.raw) != len(data):
        raise ValueError("trailing bytes after DER object")
    return root


def decode_oid(node):
    if node.tag != 0x06:
        raise ValueError("expected OBJECT IDENTIFIER")
    b = node.content
    if not b:
        raise ValueError("empty OID")
    arcs = []
    val = 0
    for byte in b:
        val = (val << 7) | (byte & 0x7F)
        if not byte & 0x80:
            arcs.append(val)
            val = 0
    if b[-1] & 0x80:
        raise ValueError("truncated OID")
    first = arcs[0]
    if first < 40:
        head = [0, first]
    elif first < 80:
        head = [1, first - 40]
    else:
        head = [2, first - 80]
    return ".".join(str(x) for x in head + arcs[1:])


def decode_integer(node):
    if node.tag != 0x02 or not node.content:
        raise ValueError("expected INTEGER")
    return int.from_bytes(node.content, "big", signed=True)


def expect(node, tag, what):
    if node.tag != tag:
        raise ValueError("%s: expected tag 0x%02x, got 0x%02x" % (what, tag, node.tag))


def parse_namevalue(node, what):
    """Parse CatNameValueContent SEQUENCE -> (tag, flags, value_bytes)."""
    expect(node, 0x30, what)
    if len(node.children) != 3:
        raise ValueError("%s: bad CAT_NAMEVALUE fields" % what)
    tag_node, flags_node, value_node = node.children
    expect(tag_node, 0x1E, what + " tag")
    expect(flags_node, 0x02, what + " flags")
    expect(value_node, 0x04, what + " value")
    return (tag_node.content.decode("utf-16-be"),
            decode_integer(flags_node), value_node.content)


def decode_utf16le_nul(raw, what):
    if len(raw) < 2 or not raw.endswith(b"\x00\x00") or len(raw) % 2:
        raise ValueError("%s: expected NUL-terminated UTF-16LE" % what)
    return raw[:-2].decode("utf-16-le")


def selftest_catalog(data, paths):
    """Parse a generated catalog and verify every member hash and attribute."""
    expected = {}
    for path in paths:
        kind, digest, name = file_digest(path)
        expected[name] = (kind, digest)
    if len(expected) != len(paths):
        raise ValueError("duplicate input basenames")

    root = parse_der(data)
    expect(root, 0x30, "ContentInfo")
    if len(root.children) != 2:
        raise ValueError("ContentInfo: wrong field count")
    if decode_oid(root.children[0]) != OID_SIGNED_DATA:
        raise ValueError("ContentInfo: not pkcs7-signedData")
    wrap = root.children[1]
    expect(wrap, 0xA0, "ContentInfo [0]")
    if len(wrap.children) != 1:
        raise ValueError("ContentInfo [0]: wrong field count")
    sd = wrap.children[0]
    expect(sd, 0x30, "SignedData")
    if len(sd.children) != 4:
        raise ValueError("SignedData: expected version, digests, content, signers")
    if decode_integer(sd.children[0]) != 1:
        raise ValueError("SignedData: version is not 1")
    expect(sd.children[1], 0x31, "SignedData digestAlgorithms")
    if sd.children[1].children:
        raise ValueError("SignedData: unsigned catalog has digest algorithms")
    expect(sd.children[3], 0x31, "SignedData signerInfos")
    if sd.children[3].children:
        raise ValueError("SignedData: unsigned catalog has signers")

    ci = sd.children[2]
    expect(ci, 0x30, "encapContentInfo")
    if len(ci.children) != 2:
        raise ValueError("encapContentInfo: wrong field count")
    if decode_oid(ci.children[0]) != OID_MS_CTL:
        raise ValueError("encapContentInfo: content type is not MS CTL")
    expect(ci.children[1], 0xA0, "encapContentInfo [0]")
    if len(ci.children[1].children) != 1:
        raise ValueError("encapContentInfo [0]: expected CTL")
    ctl = ci.children[1].children[0]
    expect(ctl, 0x30, "CTL")
    if len(ctl.children) != 6:
        raise ValueError("CTL: wrong field count")
    # subjectUsage = SEQUENCE { OID catalog list }
    su = ctl.children[0]
    expect(su, 0x30, "CTL subjectUsage")
    if len(su.children) != 1 or decode_oid(su.children[0]) != OID_CATALOG_LIST:
        raise ValueError("CTL subjectUsage: not catalog list")
    # listIdentifier must be 16 bytes
    expect(ctl.children[1], 0x04, "CTL listIdentifier")
    if len(ctl.children[1].content) != 16:
        raise ValueError("CTL listIdentifier: expected 16 bytes")
    expect(ctl.children[2], 0x17, "CTL thisUpdate")
    # subjectAlgorithm = SEQUENCE { OID .12.1.2 (version 1), NULL }
    alg = ctl.children[3]
    expect(alg, 0x30, "CTL subjectAlgorithm")
    if len(alg.children) != 2 or decode_oid(alg.children[0]) != OID_CATALOG_VERSION1:
        raise ValueError("CTL subjectAlgorithm: wrong algorithm")
    expect(alg.children[1], 0x05, "CTL subjectAlgorithm NULL")

    # Verify catalog-level OSAttr extension.
    ext = ctl.children[5]
    expect(ext, 0xA0, "CTL ctlExtensions")
    if len(ext.children) != 1:
        raise ValueError("CTL ctlExtensions: expected SEQUENCE OF")
    ext_seq = ext.children[0]
    expect(ext_seq, 0x30, "CTL extensions sequence")
    found_osa = False
    for item in ext_seq.children:
        expect(item, 0x30, "CTL Extension")
        if len(item.children) != 2:
            raise ValueError("CTL Extension: wrong field count")
        if decode_oid(item.children[0]) == OID_CAT_NAMEVALUE:
            expect(item.children[1], 0x04, "CTL extension value")
            osa_node = parse_der(item.children[1].content)
            tag, flags, val = parse_namevalue(osa_node, "OSAttr")
            if tag != "OSAttr" or flags != ATTR_FLAGS_PLAIN:
                raise ValueError("OSAttr: wrong tag or flags")
            if decode_utf16le_nul(val, "OSAttr value") != OS_ATTR:
                raise ValueError("OSAttr: wrong Windows version")
            found_osa = True
    if not found_osa:
        raise ValueError("missing OSAttr catalog attribute")

    entries = ctl.children[4]
    expect(entries, 0x30, "CTL entries")
    if len(entries.children) != len(expected):
        raise ValueError("CTL entries: expected %d members, got %d"
                         % (len(expected), len(entries.children)))
    seen = set()
    for entry in entries.children:
        expect(entry, 0x30, "CTL entry")
        if len(entry.children) != 2:
            raise ValueError("CTL entry: wrong field count")
        expect(entry.children[0], 0x04, "CTL entry hash")
        tag_text = entry.children[0].content
        if not tag_text.endswith(b"\x00\x00"):
            raise ValueError("CTL entry: tag has no NUL terminator")
        try:
            entry_hash = bytes.fromhex(tag_text[:-2].decode("utf-16-le"))
        except ValueError:
            raise ValueError("CTL entry: tag is not a hash in hex")
        if len(entry_hash) != 20 or tag_text[:-2].decode("utf-16-le") != entry_hash.hex().upper():
            raise ValueError("CTL entry: tag is not a SHA-1 in upper-case hex")
        attrs = entry.children[1]
        expect(attrs, 0x31, "CTL entry attributes")

        member_kind = None
        file_name = None
        indirect_hash = None
        indirect_oid = None
        for attr in attrs.children:
            expect(attr, 0x30, "member attribute")
            if len(attr.children) != 2:
                raise ValueError("member attribute: wrong field count")
            oid = decode_oid(attr.children[0])
            value_set = attr.children[1]
            expect(value_set, 0x31, "member attribute value")
            if len(value_set.children) != 1:
                raise ValueError("member attribute value: expected one value")
            value = value_set.children[0]
            if oid == OID_CAT_MEMBER_ATTR:
                expect(value, 0x30, "CAT_MEMBERINFO")
                if len(value.children) != 2:
                    raise ValueError("CAT_MEMBERINFO: wrong field count")
                expect(value.children[0], 0x1E, "CAT_MEMBERINFO subject GUID")
                guid = value.children[0].content.decode("utf-16-be")
                if guid not in (GUID_PE, GUID_FLAT) or decode_integer(value.children[1]) != 512:
                    raise ValueError("CAT_MEMBERINFO: unknown subject or version")
                member_kind = MEMBER_PE if guid == GUID_PE else MEMBER_FLAT
            elif oid == OID_CAT_NAMEVALUE:
                tag, flags, val = parse_namevalue(value, "File attribute")
                if tag != "File" or flags != ATTR_FLAGS_PLAIN:
                    raise ValueError("File attribute: wrong tag or flags")
                file_name = decode_utf16le_nul(val, "File attribute")
            elif oid == OID_SPC_INDIRECT_DATA:
                expect(value, 0x30, "SpcIndirectDataContent")
                if len(value.children) != 2:
                    raise ValueError("SpcIndirectDataContent: wrong field count")
                data_node, digest_info = value.children
                expect(data_node, 0x30, "SpcAttributeTypeAndOptionalValue")
                if len(data_node.children) < 1:
                    raise ValueError("SpcIndirectDataContent: missing data type")
                indirect_oid = decode_oid(data_node.children[0])
                expect(digest_info, 0x30, "DigestInfo")
                if len(digest_info.children) != 2:
                    raise ValueError("DigestInfo: wrong field count")
                da = digest_info.children[0]
                expect(da, 0x30, "DigestAlgorithm")
                if (len(da.children) != 2 or decode_oid(da.children[0]) != OID_SHA1
                        or da.children[1].tag != 0x05):
                    raise ValueError("DigestInfo: not SHA-1 with NULL")
                expect(digest_info.children[1], 0x04, "DigestInfo digest")
                indirect_hash = digest_info.children[1].content

        if member_kind is None or file_name is None or indirect_hash is None:
            raise ValueError("CTL entry missing required member attribute")
        if file_name not in expected:
            raise ValueError("unexpected catalog member %r" % file_name)
        if file_name in seen:
            raise ValueError("duplicate catalog member %r" % file_name)
        seen.add(file_name)
        exp_kind, exp_hash = expected[file_name]
        if member_kind != exp_kind:
            raise ValueError("%s: wrong member type" % file_name)
        if entry_hash != exp_hash:
            raise ValueError("%s: entry hash mismatch" % file_name)
        if indirect_hash != exp_hash:
            raise ValueError("%s: SPC_INDIRECT_DATA hash mismatch" % file_name)
        if exp_kind == MEMBER_PE and indirect_oid != OID_SPC_PE_IMAGE_DATA:
            raise ValueError("%s: wrong PE indirect data OID" % file_name)
        if exp_kind == MEMBER_FLAT and indirect_oid != OID_SPC_CAB_DATA:
            raise ValueError("%s: wrong flat-file indirect data OID" % file_name)
    if seen != set(expected):
        raise ValueError("member list mismatch")
    return len(expected)


def synthetic_pe(min_size=333):
    """Make a tiny structurally valid PE32+ image for --selftest."""
    dos = bytearray(64)
    dos[0:2] = b"MZ"
    struct.pack_into("<I", dos, 0x3C, 64)
    pe = bytearray(b"PE\x00\x00")
    pe += b"\x00" * 20                       # COFF header
    opt = bytearray(240)                     # PE32+ optional header
    struct.pack_into("<H", opt, 0, 0x20B)    # magic
    struct.pack_into("<I", opt, 108, 16)     # NumberOfRvaAndSizes
    pe += opt
    body = bytes(pe) + b"\x90" * max(0, min_size - len(dos) - len(pe))
    return bytes(dos) + body


def run_selftest(argv):
    if argv:
        if len(argv) < 2:
            raise ValueError("usage: mkcat7.py --selftest [OUTDIR file...]")
        outdir, paths = argv[0], argv[1:]
        path, blob = write_catalog(outdir, paths)
        n = selftest_catalog(open(path, "rb").read(), paths)
        print("selftest ok: %s (%d members)" % (path, n))
        return 0
    # No arguments: build a temporary mini catalog from synthetic files.
    with tempfile.TemporaryDirectory() as td:
        inf_path = os.path.join(td, "sample.inf")
        pe_path = os.path.join(td, "sample.sys")
        outdir = os.path.join(td, "out")
        with open(inf_path, "wb") as f:
            f.write(b"[Version]\r\nSignature=\"$WINDOWS NT$\"\r\n")
        with open(pe_path, "wb") as f:
            f.write(synthetic_pe())
        paths = [pe_path, inf_path]
        path, blob = write_catalog(outdir, paths)
        n = selftest_catalog(open(path, "rb").read(), paths)
        if n != 2:
            raise ValueError("synthetic selftest expected 2 members")
        print("selftest ok: synthetic PE and INF (%d members)" % n)
    return 0


# ---------------------------------------------------------------------------

def main(argv):
    selftest = False
    args = []
    for arg in argv:
        if arg == "--selftest":
            selftest = True
        else:
            args.append(arg)
    if selftest:
        try:
            return run_selftest(args)
        except Exception as exc:
            sys.stderr.write("mkcat7.py: selftest failed: %s\n" % exc)
            return 1
    if len(args) < 2:
        sys.stderr.write("usage: python3 mkcat7.py OUTDIR file...\n"
                         "       python3 mkcat7.py --selftest [OUTDIR file...]\n")
        return 2
    outdir, paths = args[0], args[1:]
    try:
        path, blob = write_catalog(outdir, paths)
    except Exception as exc:
        sys.stderr.write("mkcat7.py: %s\n" % exc)
        return 1
    print("wrote %s (%d bytes)" % (path, len(blob)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
