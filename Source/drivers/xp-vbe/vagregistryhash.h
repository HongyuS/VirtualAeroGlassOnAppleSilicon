/* SPDX-License-Identifier: MIT
 * Owner-stripe-local surface hash topology. Pure C so guest driver and
 * host concurrency regression use the same implementation. Callers must
 * own the stripe while accessing it; slot allocation is globally serialized.
 */
#ifndef VAG_REGISTRY_HASH_H
#define VAG_REGISTRY_HASH_H
#define VAG_HASH_STRIPES 32U
#define VAG_HASH_BUCKETS 1024U
/* Keep the short-index registry bounded while allowing the 5000-resource
 * native D3D9 workload plus its implicit surfaces. This increases handle
 * capacity, not virtual video memory or any per-surface byte limit. */
#define VAG_HASH_SLOTS 8192U
typedef char VAG_HASH_SHORT_INDEX_LIMIT[(VAG_HASH_SLOTS <= 32768U) ? 1 : -1];
typedef struct {
    short heads[VAG_HASH_STRIPES][VAG_HASH_BUCKETS];
    short next[VAG_HASH_SLOTS];
} VAG_REGISTRY_HASH;
static unsigned int VagHashStripe(unsigned int owner)
{
    return ((owner >> 2) ^ (owner >> 9)) & (VAG_HASH_STRIPES - 1U);
}
static unsigned int VagHashBucket(unsigned int local, unsigned int handle)
{
    unsigned int h = (local >> 3) ^ (handle * 2654435761U);
    return (h ^ (h >> 10)) & (VAG_HASH_BUCKETS - 1U);
}
static void VagHashInit(VAG_REGISTRY_HASH *h)
{
    unsigned int i,j;
    for (i=0; i<VAG_HASH_STRIPES; ++i)
        for (j=0; j<VAG_HASH_BUCKETS; ++j) h->heads[i][j] = -1;
    for (i=0; i<VAG_HASH_SLOTS; ++i) h->next[i] = -1;
}
static void VagHashInsert(VAG_REGISTRY_HASH *h, unsigned int stripe,
                          unsigned int bucket, unsigned int index)
{
    h->next[index] = h->heads[stripe][bucket];
    h->heads[stripe][bucket] = (short)index;
}
static int VagHashRemove(VAG_REGISTRY_HASH *h, unsigned int stripe,
                         unsigned int bucket, unsigned int index)
{
    short cur = h->heads[stripe][bucket], prev = -1;
    unsigned int hops = 0;
    while (cur >= 0 && (unsigned int)cur < VAG_HASH_SLOTS && hops++ < VAG_HASH_SLOTS) {
        if ((unsigned int)cur == index) {
            if (prev < 0) h->heads[stripe][bucket] = h->next[cur];
            else h->next[prev] = h->next[cur];
            h->next[cur] = -1;
            return 1;
        }
        prev = cur;
        cur = h->next[cur];
    }
    return 0;
}
#endif
