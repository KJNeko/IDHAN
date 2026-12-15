#include <folly/Singleton.h>
#include <folly/coro/BlockingWait.h>
#include <folly/executors/CPUThreadPoolExecutor.h>
#include <folly/executors/SerialExecutor.h>
#include <gtest/gtest.h>

#include <format>
#include <memory>
#include <string_view>

#include "FetchScript.hpp"
#include "idhan/downloader/IDHANJSRuntime.hpp"
#include "idhan/downloader/bindings/installBindings.hpp"

namespace idhan::js::tests
{

class DownloaderCrypto : public ::testing::Test
{
  protected:

	void SetUp() override { folly::SingletonVault::singleton()->registrationComplete(); }

	static void run( std::string_view body )
	{
		folly::CPUThreadPoolExecutor pool { 2 };
		auto work { folly::getKeepAliveToken( pool ) };
		auto js { folly::SerialExecutor::create( work ) };
		auto runtime { requireJS( installBindings( std::make_shared< IDHANJSRuntime >( JSExecutors { js, work } ) ) ) };

		const auto script { std::format(
			R"JS(
(async () => {{
    function check(condition, message) {{
        if (!condition) throw new Error(message);
    }}
    const hex = bytes => Array.from(new Uint8Array(bytes), byte => byte.toString(16).padStart(2, "0")).join("");
    const unhex = text => Uint8Array.from({{length: text.length / 2}}, (_, index) => parseInt(text.substr(index * 2, 2), 16));
    const ascii = text => Uint8Array.from(text, character => character.charCodeAt(0));
    async function rejection(promise) {{
        try {{
            await promise;
        }} catch (error) {{
            return error;
        }}
        throw new Error("The operation was not rejected");
    }}
    async function rejectsWith(promise, name, message) {{
        const error = await rejection(promise);
        check(error.name === name, `${{message}}: expected ${{name}}, received ${{error.name}} (${{error.message}})`);
    }}
    const subtle = crypto.subtle;
{}
}})()
)JS",
			body ) };
		const auto outcome_e {
			folly::coro::blockingWait( folly::coro::co_withExecutor( js, awaitScript( runtime, script ) ) )
		};
		ASSERT_TRUE( outcome_e.has_value() ) << outcome_e.error();
	}
};

TEST_F( DownloaderCrypto, DigestsMatchFipsVectors )
{
	run( R"JS(
    const abc = ascii("abc");
    check(hex(await subtle.digest("SHA-1", abc)) === "a9993e364706816aba3e25717850c26c9cd0d89d", "SHA-1");
    check(hex(await subtle.digest({name: "sha-256"}, abc)) === "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "SHA-256");
    check(hex(await subtle.digest("SHA-384", abc.buffer)) === "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed8086072ba1e7cc2358baeca134c825a7", "SHA-384");
    check(hex(await subtle.digest("SHA-512", new DataView(abc.buffer))) === "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f", "SHA-512");

    const padded = ascii("xabcx").subarray(1, 4);
    check(hex(await subtle.digest("SHA-1", padded)) === "a9993e364706816aba3e25717850c26c9cd0d89d", "Digest should respect view offsets");
    check(hex(await subtle.digest("SHA-256", new Uint8Array())) === "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "Empty digest");

    await rejectsWith(subtle.digest("MD5", abc), "NotSupportedError", "Unknown digests");
    await rejectsWith(subtle.digest("AES-CBC", abc), "NotSupportedError", "Non-digest algorithms");
    check((await rejection(subtle.digest("SHA-256"))) instanceof TypeError, "Missing data rejects");
    check((await rejection(subtle.digest("SHA-256", "abc"))) instanceof TypeError, "Strings are not BufferSources");
)JS" );
}

TEST_F( DownloaderCrypto, DigestUsesNativeBufferViewMetadata )
{
	run( R"JS(
    const bytes = ascii("xabcx");
    const typedArray = bytes.subarray(1, 4);
    const dataView = new DataView(bytes.buffer, 1, 3);
    const replacement = {
        buffer: {value: ascii("wrong").buffer},
        byteOffset: {value: 0},
        byteLength: {value: 1},
    };
    Object.defineProperties(typedArray, replacement);
    Object.defineProperties(DataView.prototype, replacement);

    const expected = "a9993e364706816aba3e25717850c26c9cd0d89d";
    check(hex(await subtle.digest("SHA-1", typedArray)) === expected, "Typed array digest should use its native slice");
    check(hex(await subtle.digest("SHA-1", dataView)) === expected, "DataView digest should use its native slice");
)JS" );
}

TEST_F( DownloaderCrypto, AesCbcMatchesNistVectors )
{
	run( R"JS(
    const key = await subtle.importKey("raw", unhex("2b7e151628aed2a6abf7158809cf4f3c"), "AES-CBC", false, ["encrypt", "decrypt"]);
    const iv = unhex("000102030405060708090a0b0c0d0e0f");
    const plain = unhex("6bc1bee22e409f96e93d7e117393172a");
    const encrypted = new Uint8Array(await subtle.encrypt({name: "AES-CBC", iv}, key, plain));
    check(encrypted.length === 32, `Padded ciphertext should be 32 bytes, received ${encrypted.length}`);
    check(hex(encrypted.subarray(0, 16)) === "7649abac8119b246cee98e9b12e9197d", "AES-128-CBC block");
    check(hex(await subtle.decrypt({name: "AES-CBC", iv}, key, encrypted)) === hex(plain), "AES-CBC round trip");

    await rejectsWith(subtle.decrypt({name: "AES-CBC", iv}, key, encrypted.subarray(0, 16)), "OperationError", "Bad padding");
    await rejectsWith(subtle.encrypt({name: "AES-CBC", iv: iv.subarray(1)}, key, plain), "OperationError", "Short IVs");
    check((await rejection(subtle.encrypt("AES-CBC", key, plain))) instanceof TypeError, "A missing IV should be a TypeError");
)JS" );
}

TEST_F( DownloaderCrypto, AesCtrMatchesNistVectorsAndWrapsTheCounterField )
{
	run( R"JS(
    const key = await subtle.importKey("raw", unhex("2b7e151628aed2a6abf7158809cf4f3c"), {name: "AES-CTR"}, false, ["encrypt", "decrypt"]);
    const counter = unhex("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff");
    const plain = unhex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e5130c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710");
    const cipher = "874d6191b620e3261bef6864990db6ce9806f66b7970fdff8617187bb9fffdff5ae4df3edbd5d35e5b4f09020db03eab1e031dda2fbe03d1792170a0f3009cee";
    check(hex(await subtle.encrypt({name: "AES-CTR", counter, length: 64}, key, plain)) === cipher, "AES-128-CTR vector");
    check(hex(await subtle.decrypt({name: "AES-CTR", counter, length: 128}, key, unhex(cipher))) === hex(plain), "AES-CTR decrypt");
    check(hex(await subtle.encrypt({name: "AES-CTR", counter, length: 64}, key, plain.subarray(0, 21))) === cipher.slice(0, 42), "Partial blocks");

    const zeros = new Uint8Array(32);
    const edge = unhex("0000000000000000ffffffffffffffff");
    const wrapped = new Uint8Array(await subtle.encrypt({name: "AES-CTR", counter: edge, length: 64}, key, zeros));
    const restarted = await subtle.encrypt({name: "AES-CTR", counter: new Uint8Array(16), length: 64}, key, zeros.subarray(0, 16));
    check(hex(wrapped.subarray(16)) === hex(restarted), "The counter field should wrap to zero");
    const carried = new Uint8Array(await subtle.encrypt({name: "AES-CTR", counter: edge, length: 128}, key, zeros));
    const next = await subtle.encrypt({name: "AES-CTR", counter: unhex("00000000000000010000000000000000"), length: 128}, key, zeros.subarray(0, 16));
    check(hex(carried.subarray(16)) === hex(next), "A 128-bit counter should carry");
    check(hex(carried.subarray(0, 16)) === hex(wrapped.subarray(0, 16)), "The first block is the same for both lengths");

    await rejectsWith(subtle.encrypt({name: "AES-CTR", counter, length: 4}, key, new Uint8Array(17 * 16)), "OperationError", "Exhausted counters");
    await rejectsWith(subtle.encrypt({name: "AES-CTR", counter, length: 0}, key, plain), "OperationError", "Zero counter length");
    await rejectsWith(subtle.encrypt({name: "AES-CTR", counter: counter.subarray(1), length: 64}, key, plain), "OperationError", "Short counters");
)JS" );
}

TEST_F( DownloaderCrypto, AesGcmMatchesSpecificationVectors )
{
	run( R"JS(
    const key = await subtle.importKey("raw", new Uint8Array(16), "AES-GCM", false, ["encrypt", "decrypt"]);
    const iv = new Uint8Array(12);
    check(hex(await subtle.encrypt({name: "AES-GCM", iv}, key, new Uint8Array())) === "58e2fccefa7e3061367f1d57a4e7455a", "GCM test case 1");
    const sealed = new Uint8Array(await subtle.encrypt({name: "AES-GCM", iv}, key, new Uint8Array(16)));
    check(hex(sealed) === "0388dace60b6a392f328c2b971b2fe78ab6e47d42cec13bdf53a67b21257bddf", "GCM test case 2");
    check(hex(await subtle.decrypt({name: "AES-GCM", iv}, key, sealed)) === hex(new Uint8Array(16)), "GCM round trip");

    const tampered = sealed.slice();
    tampered[0] ^= 1;
    await rejectsWith(subtle.decrypt({name: "AES-GCM", iv}, key, tampered), "OperationError", "Tampered ciphertext");
    await rejectsWith(subtle.decrypt({name: "AES-GCM", iv}, key, sealed.subarray(0, 8)), "OperationError", "Truncated tags");

    const additionalData = ascii("header");
    const short = new Uint8Array(await subtle.encrypt({name: "AES-GCM", iv, additionalData, tagLength: 96}, key, ascii("payload")));
    check(short.length === 7 + 12, `Expected a 96-bit tag, received ${short.length} bytes`);
    check(hex(await subtle.decrypt({name: "AES-GCM", iv, additionalData, tagLength: 96}, key, short)) === hex(ascii("payload")), "AAD round trip");
    await rejectsWith(subtle.decrypt({name: "AES-GCM", iv, additionalData: ascii("other"), tagLength: 96}, key, short), "OperationError", "Wrong additional data");
    await rejectsWith(subtle.encrypt({name: "AES-GCM", iv, tagLength: 100}, key, short), "OperationError", "Unsupported tag lengths");
)JS" );
}

TEST_F( DownloaderCrypto, HmacMatchesRfc4231Vectors )
{
	run( R"JS(
    const data = ascii("what do ya want for nothing?");
    const key = await subtle.importKey("raw", ascii("Jefe"), {name: "HMAC", hash: "SHA-256"}, false, ["sign", "verify"]);
    check(key.algorithm.name === "HMAC" && key.algorithm.hash.name === "SHA-256" && key.algorithm.length === 32, "HMAC key algorithm");
    const signature = await subtle.sign("HMAC", key, data);
    check(hex(signature) === "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843", "HMAC-SHA-256");
    check(await subtle.verify("HMAC", key, signature, data), "A valid signature should verify");
    check(!(await subtle.verify("HMAC", key, signature, ascii("what do ya want for nothing!"))), "Changed data should not verify");
    check(!(await subtle.verify("HMAC", key, new Uint8Array(signature).subarray(1), data)), "A short signature should not verify");

    const wide = await subtle.importKey("raw", ascii("Jefe"), {name: "HMAC", hash: {name: "SHA-512"}}, false, ["sign"]);
    check(hex(await subtle.sign({name: "HMAC"}, wide, data)) === "164b7a7bfcf819e2e395fbe73b56e0a387bd64222e831fd610270cd7ea2505549758bf75c05a994a6d034f65f8f0e6fdcaeab1a34d4a6b4b636e070a38bce737", "HMAC-SHA-512");
    await rejectsWith(subtle.verify("HMAC", wide, signature, data), "InvalidAccessError", "Missing verify usage");

    check((await rejection(subtle.importKey("raw", ascii("Jefe"), "HMAC", false, ["sign"]))) instanceof TypeError, "HMAC requires a hash");
    await rejectsWith(subtle.importKey("raw", new Uint8Array(), {name: "HMAC", hash: "SHA-256"}, false, ["sign"]), "DataError", "Empty HMAC keys");
    await rejectsWith(subtle.importKey("raw", ascii("Jefe"), {name: "HMAC", hash: "SHA-256", length: 40}, false, ["sign"]), "DataError", "Overlong HMAC length");
)JS" );
}

TEST_F( DownloaderCrypto, Pbkdf2MatchesRfc6070Vectors )
{
	run( R"JS(
    const key = await subtle.importKey("raw", ascii("password"), "PBKDF2", false, ["deriveBits"]);
    const salt = ascii("salt");
    check(hex(await subtle.deriveBits({name: "PBKDF2", salt, iterations: 1, hash: "SHA-1"}, key, 160)) === "0c60c80f961f0e71f3a9b524af6012062fe037a6", "PBKDF2 c=1");
    check(hex(await subtle.deriveBits({name: "PBKDF2", salt, iterations: 4096, hash: "SHA-1"}, key, 160)) === "4b007901b765489abead49d926f721d065a429c1", "PBKDF2 c=4096");
    check(hex(await subtle.deriveBits({name: "PBKDF2", salt, iterations: 1, hash: "SHA-256"}, key, 256)) === "120fb6cffcf8b32c43e7225256c4f837a86548c92ccc35480805987cb70be17b", "PBKDF2-SHA-256");
    check((await subtle.deriveBits({name: "PBKDF2", salt, iterations: 1, hash: "SHA-256"}, key, 0)).byteLength === 0, "Zero-length derivation");

    await rejectsWith(subtle.importKey("raw", ascii("password"), "PBKDF2", true, ["deriveBits"]), "SyntaxError", "Extractable PBKDF2 keys");
    await rejectsWith(subtle.deriveBits({name: "PBKDF2", salt, iterations: 1, hash: "SHA-1"}, key, 7), "OperationError", "Partial-byte lengths");
    await rejectsWith(subtle.deriveBits({name: "PBKDF2", salt, iterations: 1, hash: "SHA-1"}, key, null), "OperationError", "Null lengths");
    await rejectsWith(subtle.deriveBits({name: "PBKDF2", salt, iterations: 0, hash: "SHA-1"}, key, 160), "OperationError", "Zero iterations");
)JS" );
}

TEST_F( DownloaderCrypto, ImportedKeysDescribeAndGuardThemselves )
{
	run( R"JS(
    check(crypto.subtle instanceof SubtleCrypto, "crypto.subtle should be a SubtleCrypto");
    check(crypto.subtle === crypto.subtle, "crypto.subtle should be stable");
    const material = unhex("000102030405060708090a0b0c0d0e0f1011121314151617");
    const key = await subtle.importKey("raw", material, "aes-ctr", true, ["encrypt", "encrypt"]);
    check(key instanceof CryptoKey, "importKey should resolve to a CryptoKey");
    check(key.type === "secret" && key.extractable, "Key type and extractability");
    check(key.algorithm.name === "AES-CTR" && key.algorithm.length === 192, "AES key algorithm");
    check(key.usages.length === 1 && key.usages[0] === "encrypt", `Usages should be deduplicated: ${key.usages}`);
    check(hex(await subtle.exportKey("raw", key)) === hex(material), "Raw export");

    const counter = new Uint8Array(16);
    await rejectsWith(subtle.decrypt({name: "AES-CTR", counter, length: 64}, key, material), "InvalidAccessError", "Missing decrypt usage");
    await rejectsWith(subtle.encrypt({name: "AES-CBC", iv: counter}, key, material), "InvalidAccessError", "Algorithm mismatch");

    const hidden = await subtle.importKey("raw", material, "AES-CBC", false, ["decrypt"]);
    await rejectsWith(subtle.exportKey("raw", hidden), "InvalidAccessError", "Non-extractable export");
    await rejectsWith(subtle.exportKey("jwk", key), "NotSupportedError", "JWK export");
    await rejectsWith(subtle.importKey("raw", material.subarray(1), "AES-CBC", false, ["encrypt"]), "DataError", "Bad AES length");
    await rejectsWith(subtle.importKey("raw", material, "AES-CBC", false, ["sign"]), "SyntaxError", "Invalid AES usage");
    await rejectsWith(subtle.importKey("raw", material, "AES-CBC", false, []), "SyntaxError", "Empty usages");
    await rejectsWith(subtle.importKey("pkcs8", material, "AES-CBC", false, ["encrypt"]), "NotSupportedError", "Unsupported formats");
    await rejectsWith(subtle.importKey("raw", material, "RSA-OAEP", false, ["encrypt"]), "NotSupportedError", "Unsupported algorithms");
    check((await rejection(subtle.importKey("raw", material, "AES-CBC", false, ["frobnicate"]))) instanceof TypeError, "Unknown usages");
    check((await rejection(subtle.encrypt({name: "AES-CBC", iv: counter}, {}, material))) instanceof TypeError, "Non-key objects");
)JS" );
}

TEST_F( DownloaderCrypto, FillsRandomValuesAndUUIDs )
{
	run( R"JS(
    const bytes = new Uint8Array(64);
    const view = bytes.subarray(16, 48);
    check(crypto.getRandomValues(view) === view, "getRandomValues should return its argument");
    check(bytes.subarray(0, 16).every(byte => byte === 0) && bytes.subarray(48).every(byte => byte === 0), "Bytes outside the view changed");
    check(view.some(byte => byte !== 0), "The view was not filled");
    check(crypto.getRandomValues(new BigUint64Array(4))[0] !== undefined, "BigInt arrays");
    crypto.getRandomValues(new Uint8Array(65536));

    function throwsNamed(callback, name) {
        try {
            callback();
        } catch (error) {
            check(error.name === name, `Expected ${name}, received ${error.name}`);
            return;
        }
        throw new Error(`Expected ${name}`);
    }
    throwsNamed(() => crypto.getRandomValues(new Float64Array(4)), "TypeMismatchError");
    const floats = new Float64Array(4);
    Object.defineProperty(floats, Symbol.toStringTag, {value: "Uint8Array"});
    throwsNamed(() => crypto.getRandomValues(floats), "TypeMismatchError");

    Object.defineProperty(view, Symbol.toStringTag, {value: "Float64Array"});
    check(crypto.getRandomValues(view) === view, "Integer views should be accepted regardless of their tag");

    throwsNamed(() => crypto.getRandomValues(new DataView(new ArrayBuffer(4))), "TypeMismatchError");
    throwsNamed(() => crypto.getRandomValues(new Uint8Array(65537)), "QuotaExceededError");

    const first = crypto.randomUUID();
    check(first.length === 36 && first.split("-").map(part => part.length).join() === "8,4,4,4,12", `Bad UUID shape ${first}`);
    check(first[14] === "4" && "89ab".includes(first[19]), `Bad UUID version or variant ${first}`);
    check(first !== crypto.randomUUID(), "UUIDs should differ");
)JS" );
}

} // namespace idhan::js::tests
