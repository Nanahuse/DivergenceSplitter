#include <gtest/gtest.h>

#include <limits>

#include "divergencesplitter/capture/normalizer.hpp"
#include "test_support.hpp"

using namespace divergencesplitter;

TEST(Normalizer, CropsAndResizes) {
    FrameNormalizer normalizer(
        CropMargins{10, 10, 5, 5},
        OutputSize{40, 20},
        ResizeInterpolation::linear
    );
    const auto output = normalizer.normalize(test::solid(100, 50, 128));
    EXPECT_EQ(output.cols, 40);
    EXPECT_EQ(output.rows, 20);
}

TEST(Normalizer, RejectsCropThatDoesNotFit) {
    FrameNormalizer normalizer(CropMargins{60, 60, 0, 0});
    EXPECT_THROW(
        (void)normalizer.normalize(test::solid(100, 50, 0)),
        FrameNormalizationError
    );
}

TEST(Normalizer, RejectsCropMarginsWithoutIntegerOverflow) {
    constexpr int max_margin = std::numeric_limits<int>::max();
    FrameNormalizer horizontal(CropMargins{max_margin, max_margin, 0, 0});
    EXPECT_THROW(
        (void)horizontal.normalize(test::solid(100, 50, 0)),
        FrameNormalizationError
    );

    FrameNormalizer vertical(CropMargins{0, 0, max_margin, max_margin});
    EXPECT_THROW(
        (void)vertical.normalize(test::solid(100, 50, 0)),
        FrameNormalizationError
    );
}

TEST(Normalizer, CropMarginsAtImageBoundary) {
    FrameNormalizer full_width(CropMargins{40, 60, 0, 0});
    EXPECT_THROW(
        (void)full_width.normalize(test::solid(100, 50, 0)),
        FrameNormalizationError
    );

    FrameNormalizer full_height(CropMargins{0, 0, 20, 30});
    EXPECT_THROW(
        (void)full_height.normalize(test::solid(100, 50, 0)),
        FrameNormalizationError
    );

    FrameNormalizer one_pixel_remaining(CropMargins{40, 59, 20, 29});
    const auto output = one_pixel_remaining.normalize(test::solid(100, 50, 0));
    EXPECT_EQ(output.cols, 1);
    EXPECT_EQ(output.rows, 1);
}

TEST(Normalizer, PassthroughWhenUnconfigured) {
    FrameNormalizer normalizer;
    const auto input = test::solid(17, 9, 10);
    const auto output = normalizer.normalize(input);
    EXPECT_EQ(output.cols, 17);
    EXPECT_EQ(output.rows, 9);
}

TEST(Normalizer, CropOnly) {
    FrameNormalizer normalizer(CropMargins{2, 3, 4, 5});
    const auto output = normalizer.normalize(test::solid(20, 30, 0));
    EXPECT_EQ(output.cols, 15);
    EXPECT_EQ(output.rows, 21);
}
