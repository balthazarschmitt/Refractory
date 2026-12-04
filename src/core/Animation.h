#pragma once
// Keyframes for node params, as Blender's F-curves: a param with keys takes the curve's value at
// the current frame. Values are float vectors (one entry for numbers, bools and enums, three for
// colours); the param kind decides how a value is applied (see anim::apply in graph/Animate.h).
#include <map>
#include <vector>

#include <nlohmann/json.hpp>

namespace anim {

// How a key reaches the next one (Blender's Interpolation Mode). Bezier is Blender's default,
// with automatic clamped handles: smooth through the keys, flat at the first, last and any key
// that is a peak or a dip, so the value never swings past a key there.
enum Interp { Constant = 0, Linear = 1, Bezier = 2, kInterpCount };
inline const char* const kInterpNames[] = {"Constant", "Linear", "Bezier"};

struct Key {
    float frame = 1.0f;
    std::vector<float> value;
    int interp = Bezier;  // from this key to the next
    bool operator==(const Key&) const = default;
};

class FCurve {
public:
    const std::vector<Key>& keys() const { return keys_; }
    bool empty() const { return keys_.empty(); }
    int size() const { return int(keys_.size()); }

    // Adds a key, or replaces the value of the one already on that frame (keeping its
    // interpolation, as Blender does when re-keying).
    void insert(float frame, std::vector<float> value, int interp = Bezier);
    // Removes the key on `frame` (within half a frame); false if there is none.
    bool remove(float frame);
    // Index of the key on `frame` (within half a frame), or -1.
    int find(float frame) const;
    // Moves key i to another frame (replacing any key there) and keeps them sorted.
    void move(int i, float frame);
    void setInterp(int i, int interp);

    // The value at `frame`: the first key's before it, the last key's after it (constant
    // extrapolation), interpolated between. `stepped` forces Constant (bools, enums).
    std::vector<float> evaluate(float frame, bool stepped = false) const;

    nlohmann::json toJson() const;
    // Malformed keys are skipped; values get `width` entries (missing ones 0, NaN ones dropped).
    static FCurve fromJson(const nlohmann::json& j, int width);
    bool operator==(const FCurve&) const = default;

private:
    void sort();
    std::vector<Key> keys_;  // sorted by frame, one per frame
};

// Param index -> its curve. Only params with at least one key are present.
using Animation = std::map<int, FCurve>;

}  // namespace anim
