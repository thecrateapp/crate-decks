#include "crate/ui/skin/phraserule.h"

#include <gtest/gtest.h>

namespace {

using crate::PhraseTexts;
using crate::phraseTexts;
using crate::grid::PhrasePosition;

TEST(CratePhraseRuleTest, Texts) {
    PhrasePosition position;
    position.bar = 49;
    position.beat = 3;
    position.phrase = 4;
    position.barInPhrase = 1;
    position.beatInPhrase = 2;
    const PhraseTexts texts = phraseTexts(position);
    EXPECT_EQ(QStringLiteral("Bar · 49.3"), texts.bar);
    EXPECT_EQ(QStringLiteral("Phrase 4 · bar 1 of 16"), texts.phrase);
    EXPECT_EQ(2, texts.beatInPhrase);
}

TEST(CratePhraseRuleTest, EmptyWithoutAPosition) {
    const PhraseTexts texts = phraseTexts(std::nullopt);
    EXPECT_TRUE(texts.bar.isEmpty());
    EXPECT_TRUE(texts.phrase.isEmpty());
    EXPECT_FALSE(texts.beatInPhrase.has_value());
}

} // namespace
