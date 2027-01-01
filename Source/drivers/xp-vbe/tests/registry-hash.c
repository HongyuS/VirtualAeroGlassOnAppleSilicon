/* SPDX-License-Identifier: MIT
 * Host stress of the exact guest owner-stripe hash implementation.
 * This tests topology isolation, collision and generation reuse, not Win32k
 * callback semantics. Build: cc -O2 -Wall -Wextra -Werror -pthread registry-hash.c
 */
#include "../vagregistryhash.h"
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>

#define THREADS 8U
#define KEYS 16U
#define CYCLES 500U
#define LOCAL 0x1000U
typedef struct {
    unsigned int owner, local, handle, generation, active;
} Record;
static VAG_REGISTRY_HASH hash;
static Record records[VAG_HASH_SLOTS];
static pthread_mutex_t meta=PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t scopes[VAG_HASH_STRIPES];
static unsigned int generation=1U;
static unsigned int keys[KEYS];
static unsigned int owners[THREADS];

static int Lookup(unsigned int owner, unsigned int local, unsigned int handle)
{
    unsigned int stripe=VagHashStripe(owner);
    short cur=hash.heads[stripe][VagHashBucket(local,handle)];
    unsigned int hops=0;
    while (cur>=0) {
        Record *r;
        assert((unsigned int)cur<VAG_HASH_SLOTS && hops++<VAG_HASH_SLOTS);
        r=&records[cur];
        assert(r->active && VagHashStripe(r->owner)==stripe);
        if (r->owner==owner && r->local==local && r->handle==handle) return cur;
        cur=hash.next[cur];
    }
    return -1;
}

static void *Run(void *arg)
{
    unsigned int owner=*(unsigned int *)arg, stripe=VagHashStripe(owner);
    unsigned int cycle,j,i,indices[KEYS],gens[KEYS];
    for (cycle=0;cycle<CYCLES;++cycle) {
        pthread_mutex_lock(&scopes[stripe]);
        for(j=0;j<KEYS;++j) {
            assert(Lookup(owner,LOCAL,keys[j])<0);
            pthread_mutex_lock(&meta);
            for(i=0; i<VAG_HASH_SLOTS && records[i].active; ++i) {}
            assert(i<VAG_HASH_SLOTS && hash.next[i]==-1);
            records[i]=(Record){owner,LOCAL,keys[j],generation++,1};
            indices[j]=i; gens[j]=records[i].generation;
            VagHashInsert(&hash,stripe,VagHashBucket(LOCAL,keys[j]),i);
            pthread_mutex_unlock(&meta);
        }
        pthread_mutex_unlock(&scopes[stripe]);
        sched_yield();
        /* Other owners can have published precisely the same keys in
         * identical buckets on the same or different stripes. */
        pthread_mutex_lock(&scopes[stripe]);
        for(j=0;j<KEYS;++j) {
            int got=Lookup(owner,LOCAL,keys[j]);
            assert(got==(int)indices[j] && records[got].generation==gens[j]);
        }
        for(j=0;j<KEYS;++j) {
            i=indices[j];
            pthread_mutex_lock(&meta);
            assert(VagHashRemove(&hash,stripe,VagHashBucket(LOCAL,keys[j]),i));
            records[i].active=0;
            pthread_mutex_unlock(&meta);
            assert(Lookup(owner,LOCAL,keys[j])<0);
        }
        pthread_mutex_unlock(&scopes[stripe]);
    }
    return NULL;
}

int main(void)
{
    pthread_t workers[THREADS];
    unsigned int i,j,k,handle;
    VagHashInit(&hash);
    for (i=0;i<VAG_HASH_STRIPES;++i) pthread_mutex_init(&scopes[i],NULL);
    /* Four different stripe groups, each two colliding process IDs. */
    for (i=0;i<THREADS;++i) {
        for (k=4;k<100000;k+=4) {
            if (VagHashStripe(k)!=i/2) continue;
            for (j=0;j<i;++j) if (owners[j]==k) break;
            if (j==i) { owners[i]=k; break; }
        }
        assert(owners[i]);
    }
    for (i=0,handle=1;i<KEYS;++handle) {
        if (VagHashBucket(LOCAL,handle)==0) keys[i++]=handle;
    }
    for (i=0;i<THREADS;++i) assert(!pthread_create(&workers[i],NULL,Run,&owners[i]));
    for (i=0;i<THREADS;++i) assert(!pthread_join(workers[i],NULL));
    for (i=0;i<VAG_HASH_STRIPES;++i)
        for(j=0;j<VAG_HASH_BUCKETS;++j) assert(hash.heads[i][j]==-1);
    for (i=0;i<VAG_HASH_SLOTS;++i) assert(!records[i].active && hash.next[i]==-1);
    printf("PASS: %u concurrent owner lifecycle cycles / %u generations / all buckets drained\n",
           THREADS*CYCLES,generation-1);
    return 0;
}
