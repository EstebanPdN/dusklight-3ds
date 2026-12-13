#include "../runtime/companion_view.hpp"
#include <cassert>
#include <cmath>
#include <initializer_list>

using namespace dusk::companion;
using namespace dusk::companion::layout;
int main() {
    static_assert(XY_X[0] == XY_X[1]);
    for (int i = 0; i < 2; ++i) {
        const auto pixel = [](float x) { return std::lround(x * 240 / CANVAS_H); };
        assert(pixel(XY_X[i] + BTN) - pixel(XY_X[i]) == 41);
        assert(pixel(XY_Y[i] + BTN) - pixel(XY_Y[i]) == 41);
        assert(XY_X[i] > WX1 && XY_X[i] + BTN < W);
    }
    Snapshot s;
    assert(!hasContextPage(s));
    for (auto* available : {&s.vessel, &s.keyVisible, &s.dungeonItems}) {
        *available = true;
        assert(hasContextPage(s));
        *available = false;
    }
    for (bool context : {true, false}) {
        auto page = LeftPage::place;
        for (int i = 0; i < (context ? 3 : 2); ++i) {
            const auto next = leftPageAfterTouch(page, context, 0, 0);
            assert(next != page && (context || next != LeftPage::context));
            assert(leftPageAfterTouch(page, context, 3, 4) == next);
            assert(leftPageAfterTouch(page, context, 0, -30) == next);
            assert(leftPageAfterTouch(next, context, 0, 30) == page);
            assert(leftPageAfterTouch(page, context, 45, -30) == page);
            page = next;
        }
        assert(page == LeftPage::place);
    }
}
