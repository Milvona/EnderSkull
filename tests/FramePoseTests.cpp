#include "display/FramePose.h"

#include <iostream>
#include <locale>
#include <sstream>
#include <stdexcept>

namespace {

// Evaluate only the small, side-effect-free subset used by the emitted position channels.
// This catches sign/axis and mark-selection mistakes in actual MoLang, not a second copy of it.
class PositionExpression {
  public:
    PositionExpression(std::string_view code, int face, float cos_roll, float sin_roll)
        : code_(code), face_(static_cast<float>(face)), cos_(cos_roll), sin_(sin_roll)
    {
    }

    float read()
    {
        const auto value = choice();
        if (!code_.empty()) {
            throw std::runtime_error("unparsed MoLang position expression");
        }
        return value;
    }

  private:
    bool take(std::string_view token)
    {
        while (code_.starts_with(' ')) {
            code_.remove_prefix(1);
        }
        if (!code_.starts_with(token)) {
            return false;
        }
        code_.remove_prefix(token.size());
        return true;
    }

    void require(std::string_view token)
    {
        if (!take(token)) {
            throw std::runtime_error("malformed MoLang position expression");
        }
    }

    float atom()
    {
        if (take("-")) {
            return -atom();
        }
        if (take("(")) {
            const auto value = choice();
            require(")");
            return value;
        }
        if (take("t.f")) {
            return face_;
        }
        if (take("t.cr")) {
            return cos_;
        }
        if (take("t.sr")) {
            return sin_;
        }
        float value{};
        std::istringstream number{std::string(code_)};
        number.imbue(std::locale::classic());
        if (!(number >> std::noskipws >> value)) {
            throw std::runtime_error("unknown MoLang position operand");
        }
        code_.remove_prefix(number.eof() ? code_.size() : static_cast<std::size_t>(number.tellg()));
        return value;
    }

    float product()
    {
        auto value = atom();
        while (take("*")) {
            value *= atom();
        }
        return value;
    }

    float comparison()
    {
        const auto value = product();
        if (take("==")) {
            return value == product();
        }
        if (take("<")) {
            return value < product();
        }
        return value;
    }

    float choice()
    {
        auto value = comparison();
        while (take("||")) {
            const auto right = comparison();
            value = (value != 0 || right != 0) ? 1.0F : 0.0F;
        }
        if (!take("?")) {
            return value;
        }
        const auto yes = choice();
        require(":");
        const auto no = choice();
        return value != 0 ? yes : no;
    }

    std::string_view code_;
    float face_, cos_, sin_;
};

std::string_view assignment(std::string_view script, std::string_view name)
{
    const auto begin = script.find(name);
    if (begin == script.npos) {
        throw std::runtime_error("missing MoLang position assignment");
    }
    const auto expression = script.substr(begin + name.size());
    const auto end = expression.find(';');
    if (end == expression.npos) {
        throw std::runtime_error("unterminated MoLang position assignment");
    }
    return expression.substr(0, end);
}

}  // namespace

int main()
{
    using namespace enderskull;
    constexpr BlockPos pos{-17, 64, 32};
    constexpr std::array<Point, 6> centers{{{-16.5F, 64.75F, 32.5F},
                                            {-16.5F, 64.25F, 32.5F},
                                            {-16.5F, 64.5F, 32.75F},
                                            {-16.5F, 64.5F, 32.25F},
                                            {-16.25F, 64.5F, 32.5F},
                                            {-16.75F, 64.5F, 32.5F}}};
    constexpr std::array<Point, 6> up{{{0, 0, 1}, {0, 0, -1}, {0, 1, 0}, {0, 1, 0}, {0, 1, 0}, {0, 1, 0}}};
    constexpr std::array<Point, 6> right{
        {{1, 0, 0}, {1, 0, 0}, {-1, 0, 0}, {1, 0, 0}, {0, 0, 1}, {0, 0, -1}}};
    constexpr float half_diagonal = 0.70710678119F;
    constexpr std::array turn_cos{1.0F,  half_diagonal,  0.0F, -half_diagonal,
                                  -1.0F, -half_diagonal, 0.0F, half_diagonal};
    constexpr std::array turn_sin{0.0F, half_diagonal,  1.0F,  half_diagonal,
                                  0.0F, -half_diagonal, -1.0F, -half_diagonal};
    constexpr float world_units_per_pixel = kAnimatedPersonaScale / 16.0F;
    constexpr float radius = frame::kWidth * 0.5F;
    const auto script = frame::orientationExpression();
    const std::array channels{assignment(script, "v.head_position_x="),
                              assignment(script, "v.head_position_y="),
                              assignment(script, "v.head_position_z=")};
    const auto compensation = [&](int face, int turn) {
        const auto sample = [&](int axis) {
            return PositionExpression(channels[axis], face, turn_cos[turn], turn_sin[turn]).read() *
                   world_units_per_pixel;
        };
        return Point{sample(0), sample(1), -sample(2)};  // The yaw-zero clip's translation axes.
    };
    for (int face = 0; face < 6; ++face) {
        for (int turn = 0; turn < 8; ++turn) {
            const auto current = frame::pose(pos, face, turn);
            if (!current || current->actor.yaw != 0 || current->actor.pitch != 0 ||
                distanceSquared(current->center, centers[face]) != 0 ||
                distanceSquared(current->actor.origin, centers[face]) != 0 ||
                current->mark != frame::kOrientationBase + face * 8 + turn) {
                std::cerr << "unexpected frame transform for face " << face << ", turn " << turn << '\n';
                return 1;
            }
            const auto r = right[face], u = up[face];
            const auto s = turn_sin[turn], c = turn_cos[turn];
            const Point expected{-radius * (c * u.x + s * r.x), -radius * (c * u.y + s * r.y),
                                 -radius * (c * u.z + s * r.z)};
            if (distanceSquared(compensation(face, turn), expected) > 0.00000001F) {
                std::cerr << "wrong neck compensation for face " << face << ", turn " << turn << '\n';
                return 2;
            }
        }
        // A rapid wrap, skip, or repeated press selects an absolute pose, not another root move.
        constexpr std::array burst{0, 7, 0, 2, 2, 6, 1, 4, 0};
        for (std::size_t i = 1; i < burst.size(); ++i) {
            const auto previous = frame::pose(pos, face, burst[i - 1]);
            const auto next = frame::pose(pos, face, burst[i]);
            if (distanceSquared(previous->actor.origin, next->actor.origin) != 0 ||
                next->mark - previous->mark != burst[i] - burst[i - 1]) {
                return 3;
            }
        }
    }
    if (frame::pose(pos, -1, 0) || frame::pose(pos, 6, 0) || frame::pose(pos, 0, 8)) {
        return 4;
    }
}
