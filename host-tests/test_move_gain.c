#include <stdio.h>

#include "advp_move_gain.h"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
    long carry = 0;

    /* The measured case: units for y=588pt at 0.78pt/unit ~= 754 units;
     * scaled output must be 0.92x so iOS's 1.088x gain lands back on target. */
    CHECK(advp_move_scale_y(754, &carry) == 693, "754 -> %ld carry %ld", 754L * 92 / 100, carry);
    CHECK(carry == 68, "carry after 754: %ld", carry);

    /* Small moves accumulate via carry: 25 x dy=1 totals 23 (= 25*0.92), not 0. */
    carry = 0;
    long sum = 0;
    for (int i = 0; i < 25; i++) sum += advp_move_scale_y(1, &carry);
    CHECK(sum == 23 && carry == 0, "25x1: sum %ld carry %ld", sum, carry);

    /* Chained relative moves equal one large move. */
    carry = 0;
    long chained = 0;
    for (int i = 0; i < 4; i++) chained += advp_move_scale_y(110, &carry);
    long carry2 = 0;
    CHECK(chained == advp_move_scale_y(440, &carry2) && carry == carry2,
          "chained %ld vs single, carry %ld/%ld", chained, carry, carry2);

    /* Sign symmetry: +dy then -dy returns to start, carry back to 0. */
    carry = 0;
    long net = advp_move_scale_y(588, &carry) + advp_move_scale_y(-588, &carry);
    CHECK(net == 0 && carry == 0, "round trip net %ld carry %ld", net, carry);

    /* Zero and negative small moves. */
    carry = 0;
    CHECK(advp_move_scale_y(0, &carry) == 0 && carry == 0, "zero");
    sum = 0;
    for (int i = 0; i < 25; i++) sum += advp_move_scale_y(-1, &carry);
    CHECK(sum == -23 && carry == 0, "25x-1: sum %ld carry %ld", sum, carry);

    /* Max-range DY does not overflow (4000 * 92 fits easily in long). */
    carry = 0;
    CHECK(advp_move_scale_y(4000, &carry) == 3680 && carry == 0, "max dy");
    CHECK(advp_move_scale_y(-4000, &carry) == -3680 && carry == 0, "min dy");

    if (failures) { printf("%d failure(s)\n", failures); return 1; }
    printf("move_gain: all checks passed\n");
    return 0;
}
