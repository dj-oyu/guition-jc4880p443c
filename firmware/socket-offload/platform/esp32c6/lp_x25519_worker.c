#include "lp_x25519.h"

#include "riscv/csr.h"
#include "x25519.h"

lp_x25519_mailbox_t x25519_mailbox;

int main(void)
{
    if (__atomic_load_n(&x25519_mailbox.state, __ATOMIC_ACQUIRE) == LP_X25519_PENDING) {
        __atomic_store_n(&x25519_mailbox.state, LP_X25519_RUNNING, __ATOMIC_RELEASE);
        static const uint8_t basepoint[LP_X25519_BYTES] = {9};
        const uint32_t start = RV_READ_CSR(mcycle);
        const int result = x25519(x25519_mailbox.public_key, x25519_mailbox.private_key, basepoint, 1);
        x25519_mailbox.cycles = RV_READ_CSR(mcycle) - start;
        __atomic_store_n(&x25519_mailbox.state, result ? LP_X25519_FAILED : LP_X25519_READY,
                         __ATOMIC_RELEASE);
    }
    return 0;
}
