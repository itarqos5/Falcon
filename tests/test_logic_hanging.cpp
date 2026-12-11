#include "test_logic.hpp"

#include "falcon/world/hanging.hpp"

#include <array>
#include <cmath>

// Where a painting hangs (world/hanging.hpp): the blocks it covers and the middle of them, which is where the game puts the entity.
// No world and no graphics card: the geometry of Painting.survives/Entity position on its own.
void testHangingPlacement() {
    using falcon::placePainting;
    // South (the wall is to its north): the picture grows up and to the east, and its middle stands a 32nd of a block off the wall.
    const auto south = placePainting(0, 5, 0, 0, 2, 2);
    LCHECK(south.cells.size() == 4);
    LCHECK((south.cells[0] == std::array<int, 3>{0, 5, 0}));
    LCHECK((south.cells[1] == std::array<int, 3>{1, 5, 0}));
    LCHECK((south.cells[2] == std::array<int, 3>{0, 6, 0}));
    LCHECK((south.cells[3] == std::array<int, 3>{1, 6, 0}));
    LCHECK(std::abs(south.middle[0] - 1.0) < 1.0e-9);      // (the middle of two cells across)
    LCHECK(std::abs(south.middle[1] - 6.0) < 1.0e-9);      // (the middle of two cells up)
    LCHECK(std::abs(south.middle[2] - 0.03125) < 1.0e-9);  // (the wall's face is at z 0: 0.5 back from the cell's middle, plus 1/32)

    // North: the wall is on the other side, so the picture stands the other way off it and its right is to the west.
    const auto north = placePainting(0, 5, 0, 2, 2, 1);
    LCHECK((north.cells[0] == std::array<int, 3>{0, 5, 0}));
    LCHECK((north.cells[1] == std::array<int, 3>{-1, 5, 0}));
    LCHECK(std::abs(north.middle[0] - 0.0) < 1.0e-9);
    LCHECK(std::abs(north.middle[2] - 0.96875) < 1.0e-9);

    // East: a two-wide picture grows along -z (the right of someone looking at it from the east).
    const auto east = placePainting(0, 5, 0, 3, 2, 1);
    LCHECK((east.cells[1] == std::array<int, 3>{0, 5, -1}));
    LCHECK(std::abs(east.middle[0] - 0.03125) < 1.0e-9);
    LCHECK(std::abs(east.middle[2] - 0.0) < 1.0e-9);

    // A one-block picture is the item frame's own place: the middle of its cell, a 32nd off the wall.
    const auto one = placePainting(7, -20, 3, 1, 1, 1);  // west: the wall is to its east
    LCHECK(one.cells.size() == 1 && (one.cells[0] == std::array<int, 3>{7, -20, 3}));
    LCHECK(std::abs(one.middle[0] - 7.96875) < 1.0e-9);
    LCHECK(std::abs(one.middle[1] + 19.5) < 1.0e-9);
    LCHECK(std::abs(one.middle[2] - 3.5) < 1.0e-9);

    // A size of nothing is still one block (a variant file with no size in it must not make an empty picture).
    LCHECK(placePainting(0, 0, 0, 0, 0, 0).cells.size() == 1);
    // Every facing covers as many cells as its size, and its middle is 1/32 of a block in front of the wall's own face.
    for (int facing = 0; facing < falcon::kHangingFacings; ++facing) {
        const auto place = placePainting(10, 30, -4, facing, 4, 3);
        LCHECK(place.cells.size() == 12);
        LCHECK(std::abs(place.middle[1] - 31.5) < 1.0e-9);
        const bool acrossX = facing == 1 || facing == 3;
        const int step = acrossX ? falcon::kFacingStep[facing][0] : falcon::kFacingStep[facing][1];
        const double along = acrossX ? 10.0 : -4.0;
        const double face = step > 0 ? along : along + 1.0;  // (the wall is the block the picture's back rests on)
        const double middle = place.middle[acrossX ? 0 : 2];
        LCHECK(std::abs(middle - (face + 0.03125 * step)) < 1.0e-9);
    }
}
