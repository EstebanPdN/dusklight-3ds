#include "ram_cuts.hpp"
#include <cassert>
#include <cstring>

using namespace dusk::native;

int main() {
    assert(!std::strcmp(ramcuts::text(), "indices=1 aramtail=1 gxring=1"));
    assert(ramcuts::parse("none") == 0 && !ramcuts::on(ramcuts::Cut::indices));
    assert(!std::strcmp(ramcuts::text(), "indices=0 aramtail=0 gxring=0"));
    assert(ramcuts::parse("indices=1\n") == 0 && ramcuts::on(ramcuts::Cut::indices));
    assert(!std::strcmp(ramcuts::text(), "indices=1 aramtail=0 gxring=0"));
    assert(ramcuts::parse("  all \r\n") == 0 && ramcuts::on(ramcuts::Cut::indices));
    assert(!std::strcmp(ramcuts::text(), "indices=1 aramtail=1 gxring=1"));
    assert(ramcuts::parse("indices=0 bogus indices=2 indices") == 3 && !ramcuts::on(ramcuts::Cut::indices));
    assert(ramcuts::parse("") == 0);
    return 0;
}
