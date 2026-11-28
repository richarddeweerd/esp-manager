#include <core/Sha256.h>
#include <unity.h>

#include <string>

using espmgr::sha256;
using espmgr::toHex;

void setUp()
{
}

void tearDown()
{
}

std::string hex(const std::string& text)
{
    return toHex(sha256(text));
}

// The examples in FIPS 180-4 (NIST's "SHA256.pdf").
void test_fips_180_examples()
{
    TEST_ASSERT_EQUAL_STRING("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
                             hex("").c_str());
    TEST_ASSERT_EQUAL_STRING("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
                             hex("abc").c_str());
    TEST_ASSERT_EQUAL_STRING(
        "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
        hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq").c_str());
    TEST_ASSERT_EQUAL_STRING("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0",
                             hex(std::string(1000000, 'a')).c_str());
}

// Where the padding needs a second block, or a block ends exactly.
void test_lengths_around_the_block_size()
{
    TEST_ASSERT_EQUAL_STRING("9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318",
                             hex(std::string(55, 'a')).c_str());
    TEST_ASSERT_EQUAL_STRING("b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a",
                             hex(std::string(56, 'a')).c_str());
    TEST_ASSERT_EQUAL_STRING("7d3e74a05d7db15bce4ad9ec0658ea98e3f06eeecf16b4c6fff2da457ddc2f34",
                             hex(std::string(63, 'a')).c_str());
    TEST_ASSERT_EQUAL_STRING("ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb",
                             hex(std::string(64, 'a')).c_str());
    TEST_ASSERT_EQUAL_STRING("635361c48bb9eab14198e76ea8ab7f1a41685d6ad62aa9146d301d4f17eb0ae0",
                             hex(std::string(65, 'a')).c_str());
    TEST_ASSERT_EQUAL_STRING("31eba51c313a5c08226adf18d4a359cfdfd8d2e816b13f4af952f7ea6584dcfb",
                             hex(std::string(119, 'a')).c_str());
    TEST_ASSERT_EQUAL_STRING("2f3d335432c70b580af0e8e1b3674a7c020d683aa5f73aaaedfdc55af904c21c",
                             hex(std::string(120, 'a')).c_str());
}

int main()
{
    UNITY_BEGIN();
    RUN_TEST(test_fips_180_examples);
    RUN_TEST(test_lengths_around_the_block_size);
    return UNITY_END();
}
