#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "board_key_admission.h"

int main(void)
{
    board_key_admission_t gate = {0};
    assert(!board_key_admit(&gate, 0u, 2u, 0u));
    assert(!board_key_admit(&gate, 1u, 2u, 1499u));
    assert(!board_key_admit(&gate, 2u, 2u, 1500u));
    assert(board_key_admit(&gate, 0u, 2u, 1500u));
    assert(board_key_admit(&gate, 1u, 2u, UINT32_MAX));
    assert(board_key_admit(&gate, 0u, 2u, 0u));
    assert(board_key_admit(&gate, 1u, 2u, 42u));
    puts("Board key admission: boot quiet window, invalid key and uptime wrap passed");
    return 0;
}
