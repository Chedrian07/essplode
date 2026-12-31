// SPDX-License-Identifier: GPL-3.0-only
import CryptoKit
import Foundation
import Security

/// glibc SHA-512 crypt (`$6$`) implementation following Ulrich Drepper's specification
/// ("Unix crypt using SHA-256 and SHA-512", version 0.4, 2008-04-03).
enum ShaCrypt {
    static let defaultRounds = 5000
    static let minRounds = 1000
    static let maxRounds = 999_999_999
    static let maxSaltLength = 16

    private static let alphabet = Array("./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz".utf8)
    private static let hashLength = 64

    /// Generates a random 16-character crypt salt using `SecRandomCopyBytes`.
    /// Each byte is masked to 6 bits, avoiding modulo bias since the alphabet has 64 entries.
    static func randomSalt(length: Int = maxSaltLength) -> String {
        let count = max(1, min(maxSaltLength, length))
        var bytes = [UInt8](repeating: 0, count: count)
        let status = SecRandomCopyBytes(kSecRandomDefault, count, &bytes)
        precondition(status == errSecSuccess, "SecRandomCopyBytes failed with status \(status)")
        return String(bytes: bytes.map { alphabet[Int($0 & 0x3f)] }, encoding: .ascii)!
    }

    /// Returns a `$6$` SHA-512 crypt hash using a fresh random 16-char salt and default 5000 rounds.
    static func sha512Crypt(password: String) -> String {
        sha512Crypt(password: password, salt: randomSalt(), rounds: nil)
    }

    /// Returns an unknowable `$6$` hash derived from 32 random bytes (never stores or returns the input).
    static func randomUnknowableHash() -> String {
        var secret = [UInt8](repeating: 0, count: 32)
        let status = SecRandomCopyBytes(kSecRandomDefault, secret.count, &secret)
        precondition(status == errSecSuccess, "SecRandomCopyBytes failed with status \(status)")
        let password = Data(secret).base64EncodedString()
        return sha512Crypt(password: password, salt: randomSalt(), rounds: nil)
    }

    /// Computes a glibc `$6$` SHA-512 crypt hash.
    /// - Parameters:
    ///   - password: Plaintext password (UTF-8 encoded).
    ///   - salt: Salt string (truncated to 16 bytes; stops at the first `$` if present).
    ///   - rounds: Optional explicit round count. When non-nil, clamped to `1000...999_999_999` and
    ///     emitted as `rounds=<n>$`. When nil, uses 5000 rounds and omits `rounds=` from the output.
    static func sha512Crypt(password: String, salt: String, rounds explicitRounds: Int? = nil) -> String {
        let key = Array(password.utf8)
        let rawSalt = salt.split(separator: "$", maxSplits: 1, omittingEmptySubsequences: false).first.map(String.init) ?? ""
        let saltBytes = Array(rawSalt.utf8.prefix(maxSaltLength))
        let saltText = String(decoding: saltBytes, as: UTF8.self)
        let rounds = explicitRounds.map { min(maxRounds, max(minRounds, $0)) } ?? defaultRounds

        // Steps 1–3: digest A = SHA512(key + salt + ...)
        var ctxA = SHA512()
        ctxA.update(data: key)
        ctxA.update(data: saltBytes)

        // Steps 4–8: digest B = SHA512(key + salt + key)
        var ctxB = SHA512()
        ctxB.update(data: key)
        ctxB.update(data: saltBytes)
        ctxB.update(data: key)
        let digestB = Array(ctxB.finalize())

        // Steps 9–10: add digest B for each byte of key length
        var remaining = key.count
        while remaining > hashLength {
            ctxA.update(data: digestB)
            remaining -= hashLength
        }
        if remaining > 0 {
            ctxA.update(data: digestB.prefix(remaining))
        }

        // Step 11: for each bit of key.count from LSB to MSB, add digest B (1) or key (0)
        var cnt = key.count
        while cnt > 0 {
            if (cnt & 1) != 0 {
                ctxA.update(data: digestB)
            } else {
                ctxA.update(data: key)
            }
            cnt >>= 1
        }

        // Step 12: finish digest A
        var digestA = Array(ctxA.finalize())

        // Steps 13–15: digest DP = SHA512(key repeated key.count times)
        var ctxDP = SHA512()
        for _ in 0..<key.count {
            ctxDP.update(data: key)
        }
        let digestDP = Array(ctxDP.finalize())

        // Step 16: byte sequence P of length key.count from repeated DP
        var pBytes = [UInt8]()
        pBytes.reserveCapacity(key.count)
        remaining = key.count
        while remaining > hashLength {
            pBytes.append(contentsOf: digestDP)
            remaining -= hashLength
        }
        if remaining > 0 {
            pBytes.append(contentsOf: digestDP.prefix(remaining))
        }

        // Steps 17–19: digest DS = SHA512(salt repeated 16 + A[0] times)
        var ctxDS = SHA512()
        let dsCount = 16 + Int(digestA[0])
        for _ in 0..<dsCount {
            ctxDS.update(data: saltBytes)
        }
        let digestDS = Array(ctxDS.finalize())

        // Step 20: byte sequence S of length salt.count from repeated DS
        var sBytes = [UInt8]()
        sBytes.reserveCapacity(saltBytes.count)
        remaining = saltBytes.count
        while remaining > hashLength {
            sBytes.append(contentsOf: digestDS)
            remaining -= hashLength
        }
        if remaining > 0 {
            sBytes.append(contentsOf: digestDS.prefix(remaining))
        }

        // Step 21: mixing loop
        for i in 0..<rounds {
            var ctxC = SHA512()
            if (i & 1) != 0 {
                ctxC.update(data: pBytes)
            } else {
                ctxC.update(data: digestA)
            }
            if (i % 3) != 0 {
                ctxC.update(data: sBytes)
            }
            if (i % 7) != 0 {
                ctxC.update(data: pBytes)
            }
            if (i & 1) != 0 {
                ctxC.update(data: digestA)
            } else {
                ctxC.update(data: pBytes)
            }
            digestA = Array(ctxC.finalize())
        }

        // Step 22: encode digest A in glibc's SHA-512 permutation
        var out = "$6$"
        if explicitRounds != nil {
            out += "rounds=\(rounds)$"
        }
        out += saltText
        out += "$"

        var encoded = [UInt8]()
        encoded.reserveCapacity(86)
        func b64From24Bit(_ b2: UInt8, _ b1: UInt8, _ b0: UInt8, _ count: Int) {
            var w = (UInt32(b2) << 16) | (UInt32(b1) << 8) | UInt32(b0)
            for _ in 0..<count {
                encoded.append(alphabet[Int(w & 0x3f)])
                w >>= 6
            }
        }

        b64From24Bit(digestA[0],  digestA[21], digestA[42], 4)
        b64From24Bit(digestA[22], digestA[43], digestA[1],  4)
        b64From24Bit(digestA[44], digestA[2],  digestA[23], 4)
        b64From24Bit(digestA[3],  digestA[24], digestA[45], 4)
        b64From24Bit(digestA[25], digestA[46], digestA[4],  4)
        b64From24Bit(digestA[47], digestA[5],  digestA[26], 4)
        b64From24Bit(digestA[6],  digestA[27], digestA[48], 4)
        b64From24Bit(digestA[28], digestA[49], digestA[7],  4)
        b64From24Bit(digestA[50], digestA[8],  digestA[29], 4)
        b64From24Bit(digestA[9],  digestA[30], digestA[51], 4)
        b64From24Bit(digestA[31], digestA[52], digestA[10], 4)
        b64From24Bit(digestA[53], digestA[11], digestA[32], 4)
        b64From24Bit(digestA[12], digestA[33], digestA[54], 4)
        b64From24Bit(digestA[34], digestA[55], digestA[13], 4)
        b64From24Bit(digestA[56], digestA[14], digestA[35], 4)
        b64From24Bit(digestA[15], digestA[36], digestA[57], 4)
        b64From24Bit(digestA[37], digestA[58], digestA[16], 4)
        b64From24Bit(digestA[59], digestA[17], digestA[38], 4)
        b64From24Bit(digestA[18], digestA[39], digestA[60], 4)
        b64From24Bit(digestA[40], digestA[61], digestA[19], 4)
        b64From24Bit(digestA[62], digestA[20], digestA[41], 4)
        b64From24Bit(0,           0,           digestA[63], 2)

        out += String(bytes: encoded, encoding: .ascii)!
        return out
    }

    #if DEBUG
    /// Official test vectors from Ulrich Drepper's SHA-crypt specification plus boundary checks.
    /// Returns true if every vector matches exactly.
    static func selfTest() -> Bool {
        let vectors: [(salt: String, rounds: Int?, password: String, expected: String)] = [
            ("saltstring", nil, "Hello world!",
             "$6$saltstring$svn8UoSVapNtMuq1ukKS4tPQd8iKwSMHWjl/O817G3uBnIFNjnQJuesI68u4OTLiBFdcbYEdFCoEOfaS35inz1"),
            ("saltstringsaltstring", 10000, "Hello world!",
             "$6$rounds=10000$saltstringsaltst$OW1/O6BYHV6BcXZu8QVeXbDWra3Oeqh0sbHbbMCVNSnCM/UrjmM0Dp8vOuZeHBy/YTBmSK6H9qs/y3RnOaw5v."),
            ("toolongsaltstring", 5000, "This is just a test",
             "$6$rounds=5000$toolongsaltstrin$lQ8jolhgVRVhY4b5pZKaysCLi0QBxGoNeKQzQ3glMhwllF7oGDZxUhx1yxdYcz/e1JSbq3y6JMxxl8audkUEm0"),
            ("saltstringsaltstring", 123456, "a very much longer text to encrypt.  This one even stretches over morethan one line.",
             "$6$rounds=123456$saltstringsaltst$LteYRygdFXse9dTV2Z3cWC7r7G2.xh0CnY/fLmpb5fYt4XCORoTfva4IZKBfwSZLcdpbonL.Z/tWWCjrxQM2h1"),
            ("short", 1000, "we have a short salt string but not a short password",
             "$6$rounds=1000$short$yKjiOaKKa9hmO09NoaGIIFVrNG7WY8CArzJJlZJ5viSZrI9TzqYa2t7AA6THmblNo18mGtDJZYi2nxBwwsjsN."),
            ("short", 5000, "a short string",
             "$6$rounds=5000$short$l5pisUgX7mbr2YP0LfYbOFex0.SfKFfhUlSn0A8YZmnOlgSYQOrXvl.et4tW3Msf7a08XXGUsH2MSa5lCseeq/"),
            ("saltstring", nil, "a",
             "$6$saltstring$MO53nAXQUKXVLlsbiXyPgMsR6q10N7eF7sPvanwdXnEeCj5kE3eYaRvFv0wVW1UZ4SnNTzc1v4OCOq1ASDQZY0"),
            ("saltstring", nil, String(repeating: "A", count: 64),
             "$6$saltstring$RZZwQPl.qyVlsQ3.2z6wYufLWeclyXI/K6mjnNndMoGMRBxORqXwj905eMVgaElKcnZ5mvSyjrf0Reeszg/oX."),
            ("saltstring", nil, String(repeating: "A", count: 65),
             "$6$saltstring$Rt5HUw1QlHuJStwBav3eG.5kZZO2bAbwQz595xv4EHo9q6BEM75nvJLPfFDJ6oKNJfhcaeMSWKfUrkz/wtfa51"),
            ("saltstring", nil, "café",
             "$6$saltstring$iTVOyjtaxCkzjzX4/IF3TKSgXVGPdwBocMjGZLhMrup2QtQX/Ntad2qG5WCpmGPws0LZ/SYOvfqld.s1MYdmx."),
            ("saltstring", 500, "Hello world!",
             "$6$rounds=1000$saltstring$"), // checked by prefix below
        ]
        for (index, v) in vectors.enumerated() {
            let got = sha512Crypt(password: v.password, salt: v.salt, rounds: v.rounds)
            if index == vectors.count - 1 {
                if !got.hasPrefix(v.expected) { return false }
            } else if got != v.expected {
                return false
            }
        }
        let randomSaltValue = randomSalt()
        guard randomSaltValue.count == maxSaltLength else { return false }
        let autoHash = sha512Crypt(password: "test-password")
        guard autoHash.hasPrefix("$6$"), autoHash.split(separator: "$", omittingEmptySubsequences: false).count == 4 else { return false }
        return true
    }
    #endif
}
