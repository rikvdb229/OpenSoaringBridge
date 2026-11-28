#include <gtest/gtest.h>

#include "nmea/checksum.hpp"

using namespace nmea;

TEST(Checksum, EmptyBody) {
    EXPECT_EQ(checksum(""), 0x00);
}

TEST(Checksum, SingleA) {
    EXPECT_EQ(checksum("A"), 0x41);
}

TEST(Checksum, PFLAX) {
    // P^F^L^A^X = 0x50^0x46^0x4C^0x41^0x58 = 0x43
    EXPECT_EQ(checksum("PFLAX"), 0x43);
}

TEST(Checksum, VerifyValidUpperHex) {
    EXPECT_TRUE(verify("$PFLAX*43"));
}

TEST(Checksum, VerifyValidWithCRLF) {
    EXPECT_TRUE(verify("$PFLAX*43\r\n"));
}

TEST(Checksum, VerifyValidLowerHex) {
    EXPECT_TRUE(verify("$PFLAX*43\n"));  // baseline
    // Checksum digit 'a' maps to 10; build a body whose checksum uses hex letters.
    // 'k' = 0x6B → checksum = 0x6B; hex "6B" is uppercase — emulate lowercase:
    EXPECT_TRUE(verify("$k*6b"));
}

TEST(Checksum, VerifyBadChecksum) {
    EXPECT_FALSE(verify("$PFLAX*99"));
}

TEST(Checksum, VerifyMissingStar) {
    EXPECT_FALSE(verify("$PFLAX"));
}

TEST(Checksum, VerifyNoDollar) {
    EXPECT_FALSE(verify("PFLAX*43"));
}

TEST(Checksum, VerifyEmpty) {
    EXPECT_FALSE(verify(""));
}

TEST(Checksum, VerifyTooShort) {
    EXPECT_FALSE(verify("$*"));
}

TEST(Checksum, VerifyNonHexDigits) {
    EXPECT_FALSE(verify("$PFLAX*XY"));
}
