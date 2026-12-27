#pragma once

namespace kachakacha::v2::domain {

//! 折れ帯の端を閉じる方法。既存の図面の再構築では旧来の対角線を変えない。
enum class ThickenSideMethod {
    Legacy,
    RuledV1,
};

} // namespace kachakacha::v2::domain
