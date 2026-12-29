/*========================================================================
               Copyright (C) 1996-2002 by Jorn Lind-Nielsen
                            All rights reserved

    Permission is hereby granted, without written agreement and without
    license or royalty fees, to use, reproduce, prepare derivative
    works, distribute, and display this software and its documentation
    for any purpose, provided that (1) the above copyright notice and
    the following two paragraphs appear in all copies of the source code
    and (2) redistributions, including without limitation binaries,
    reproduce these notices in the supporting documentation. Substantial
    modifications to this software may be copyrighted by their authors
    and need not follow the licensing terms described here, provided
    that the new terms are clearly indicated in all files where they apply.

    IN NO EVENT SHALL JORN LIND-NIELSEN, OR DISTRIBUTORS OF THIS
    SOFTWARE BE LIABLE TO ANY PARTY FOR DIRECT, INDIRECT, SPECIAL,
    INCIDENTAL, OR CONSEQUENTIAL DAMAGES ARISING OUT OF THE USE OF THIS
    SOFTWARE AND ITS DOCUMENTATION, EVEN IF THE AUTHORS OR ANY OF THE
    ABOVE PARTIES HAVE BEEN ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

    JORN LIND-NIELSEN SPECIFICALLY DISCLAIM ANY WARRANTIES, INCLUDING,
    BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND
    FITNESS FOR A PARTICULAR PURPOSE. THE SOFTWARE PROVIDED HEREUNDER IS
    ON AN "AS IS" BASIS, AND THE AUTHORS AND DISTRIBUTORS HAVE NO
    OBLIGATION TO PROVIDE MAINTENANCE, SUPPORT, UPDATES, ENHANCEMENTS, OR
    MODIFICATIONS.
========================================================================*/

/*************************************************************************
  $Header: /cvsroot/buddy/buddy/src/cache.h,v 1.1.1.1 2004/06/25 13:22:34 haimcohen Exp $
  FILE:  cache.h
  DESCR: Cache class for caching apply/exist etc. results
  AUTH:  Jorn Lind
  DATE:  (C) june 1997
*************************************************************************/

#ifndef _CACHE_H
#define _CACHE_H

typedef struct
{
   union
   {
      double dres;
      int res;
   } r;
   int r2;
   int a,b,c,d;
   unsigned int generation;
} BddCacheData;


typedef struct
{
   BddCacheData *table;
   int tablesize;
   unsigned int current_generation;
} BddCache;


extern int  BddCache_init(BddCache *, int);
extern void BddCache_done(BddCache *);
extern int  BddCache_resize(BddCache *, int);
extern void BddCache_reset(BddCache *);

#ifndef HASHRANGE   /* also in kernel.h; see the comment there */
#define HASHRANGE(h, n) \
   ((unsigned int)(((unsigned long long)(unsigned int)(h) * (unsigned int)(n)) >> 32))
#endif

/* hash must come from the HASHn macros in kernel.h: HASHRANGE does no
   mixing of its own. */
#define BddCache_lookup(cache, hash) (&(cache)->table[HASHRANGE((hash), (cache)->tablesize)])

#define BddCache_is_valid(cache, entry) \
    ((entry)->generation == (cache)->current_generation)

#define BddCache_store(entry, cache, as, bs, cs, ress) \
   (((entry)->a = as), \
    ((entry)->b = bs), \
    ((entry)->c = cs), \
    ((entry)->d = -1), \
    ((entry)->r.res = ress), \
    ((entry)->generation = (cache)->current_generation))

#define BddCache_store4(entry, cache, as, bs, cs, ds, ress)\
   (((entry)->a = as), \
    ((entry)->b = bs), \
    ((entry)->c = cs), \
    ((entry)->d = ds), \
    ((entry)->r.res = ress), \
    ((entry)->generation = (cache)->current_generation))

#define BddCache_store_pair(entry, cache, as, bs, cs, ds, res1, res2) \
   (((entry)->a = as), \
    ((entry)->b = bs), \
    ((entry)->c = cs), \
    ((entry)->d = ds), \
    ((entry)->r.res = res1), \
    ((entry)->r2 = res2), \
    ((entry)->generation = (cache)->current_generation))

/* Split size_t into 32-bit halves for cache identity (LP64: both matter).
 * Hi uses >>16>>16 so a 32-bit value never shifts by its full width. */
#define CACHE_SIZE_T_LO(p) ((int)(unsigned int)(p))
#define CACHE_SIZE_T_HI(p) ((int)(unsigned int)((((unsigned long long)(p)) >> 16) >> 16))

/* Store a,b,c plus full size_t param as (d=lo, r2=hi). */
#define BddCache_store4_sizet(entry, cache, as, bs, cs, param, ress) \
   (((entry)->a = as), \
    ((entry)->b = bs), \
    ((entry)->c = cs), \
    ((entry)->d = CACHE_SIZE_T_LO(param)), \
    ((entry)->r2 = CACHE_SIZE_T_HI(param)), \
    ((entry)->r.res = ress), \
    ((entry)->generation = (cache)->current_generation))

/* Unary-style key: param lo in b, hi in r2 (d unused / -1). */
#define BddCache_store_sizet_b(entry, cache, as, param, cs, ress) \
   (((entry)->a = as), \
    ((entry)->b = CACHE_SIZE_T_LO(param)), \
    ((entry)->c = cs), \
    ((entry)->d = -1), \
    ((entry)->r2 = CACHE_SIZE_T_HI(param)), \
    ((entry)->r.res = ress), \
    ((entry)->generation = (cache)->current_generation))
#endif /* _CACHE_H */


/* EOF */
