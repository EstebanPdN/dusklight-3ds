#pragma once

namespace dusk::native {
// Change at picture boundaries. Leave room to pay for rendering at the
// larger size before switching back, so one heavy pan cannot cause flicker.
struct SceneScale {
    bool reduced{};
    unsigned consecutive{};

    void observe(float gpuMilliseconds) {
        // 20 ms remains below a 33.3 ms budget after a 1.5625x pixel increase.
        const bool needsChange=reduced?gpuMilliseconds<20.0f:gpuMilliseconds>34.0f;
        if(!needsChange){consecutive=0;return;}
        const unsigned required=reduced?90:8;
        if(++consecutive<required)return;
        reduced=!reduced;
        consecutive=0;
    }
};
}
