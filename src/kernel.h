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
  $Header: /cvsroot/buddy/buddy/src/kernel.h,v 1.2 2004/07/13 20:51:49 haimcohen Exp $
  FILE:  kernel.h
  DESCR: Kernel specific definitions for BDD package
  AUTH:  Jorn Lind
  DATE:  (C) june 1997
*************************************************************************/

#ifndef _KERNEL_H
#define _KERNEL_H

/*=== Includes =========================================================*/

#include <limits.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include "bdd.h"
#include "terminal.h"

/*=== SANITY CHECKS ====================================================*/

   /* Make sure we use at least 32 bit integers */
#if (INT_MAX < 0x7FFFFFFF)
#error The compiler does not support 4 byte integers!
#endif


   /* Sanity check argument and return eventual error code */
#define CHECK(r)\
   if (!bddrunning) return bdd_error(BDD_RUNNING);\
   else if ((r) < 0  ||  (r) >= bddnodesize){ printf("check\n"); fflush(stdout);return bdd_error(BDD_ILLBDD);}\
   else if (r >= 2 && LOW(r) == -1) { printf("check2\n"); fflush(stdout);return bdd_error(BDD_ILLBDD); }\

   /* Sanity check argument and return eventually the argument 'a' */
#define CHECKa(r,a)\
   if (!bddrunning) { bdd_error(BDD_RUNNING); return (a); }\
   else if ((r) < 0  ||  (r) >= bddnodesize)\
     { printf("checkA\n"); fflush(stdout); bdd_error(BDD_ILLBDD); return (a); }\
   else if (r >= 2 && LOW(r) == -1)\
     {printf("checkA2 %d\n", r); fflush(stdout);bdd_error(BDD_ILLBDD); return (a); }

#define CHECKn(r)\
   if (!bddrunning) { bdd_error(BDD_RUNNING); return; }\
   else if ((r) < 0  ||  (r) >= bddnodesize)\
     { printf("checkn\n"); fflush(stdout);bdd_error(BDD_ILLBDD); return; }\
   else if (r >= 2 && LOW(r) == -1)\
     { printf("checkn2\n"); fflush(stdout);bdd_error(BDD_ILLBDD); return; }

#define MAXLEVEL 0x1FFFFF

/*=== SEMI-INTERNAL TYPES ==============================================*/

typedef struct s_BddNode /* Node table entry */
{
union{
      struct{
            int high; // 32 bit
            int low; // 32 bit
      }; // for non-terminal nodes
      
      struct{
         union{
               char     charVal;
               unsigned unsignedVal;
               int      intVal; 
               float    floatVal;
         };
      }; // for terminal nodes with values in them

      struct{
         unsigned index;
         mtbdd_terminal_type type;
      }; // for terminal nodes with values in external table


   };
   
   unsigned int refcou : 10;
   unsigned int level  : 21;
   unsigned int mark   : 1;

   int hash;
   int next;
} BddNode;


/*=== KERNEL VARIABLES =================================================*/

#ifdef CPLUSPLUS
extern "C" {
#endif

extern int          bddrunning;         /* Flag - package initialized */
extern int          bdderrorcond;       /* Some error condition was met */
extern unsigned int bdderrorcount;      /* Number of bdd_error calls so far */
extern int          bddnodesize;        /* Number of allocated nodes */
extern int          bddmaxnodesize;     /* Maximum allowed number of nodes */
extern int          bddmaxnodeincrease; /* Max. # of nodes used to inc. table */
extern BddNode*     bddnodes;           /* All of the bdd nodes */
extern int          bddvarnum;          /* Number of defined BDD variables */
extern int*         bddrefstack;        /* Internal node reference stack */
extern int*         bddrefstacktop;     /* Internal node reference stack top */
extern int*         bddrefstackend;     /* One-past-end of bddrefstack */
extern int          mtbddTerminalUsed;  /* Number of allocated terminal values */
extern int          mtbddmaxTerminalSize;
extern int          mtbddLastValueIndex;
extern int*         bddvar2level;
extern int*         bddlevel2var;
extern jmp_buf      bddexception;
extern int          bddreorderdisabled;
extern int          bddresized;
extern bddCacheStat bddcachestats;

extern int checkSameChildren;
extern void(*customFree)(void*);
extern int mtbdd;
extern int mtbdd_apply_invalid_value_flag;
extern int mtbdd_operation_invalid_value_flag;

#define FLAG_INVALID_APPLY() (mtbdd_apply_invalid_value_flag = 1)
#define FLAG_VALID_APPLY() (mtbdd_apply_invalid_value_flag = 0)
#define APPLY_RESULT_VALID (mtbdd_apply_invalid_value_flag == 0)
#define APPLY_RESULT_INVALID (mtbdd_apply_invalid_value_flag != 0)
#define FLAG_INVALID_OPERATION()    (mtbdd_operation_invalid_value_flag = 1)
#define FLAG_VALID_OPERATION()      (mtbdd_operation_invalid_value_flag = 0)
#define OPERATION_RESULT_VALID    (mtbdd_operation_invalid_value_flag == 0)
#define OPERATION_RESULT_INVALID  (mtbdd_operation_invalid_value_flag != 0)


#ifdef CPLUSPLUS
}
#endif


/*=== KERNEL DEFINITIONS ===============================================*/

#define MAXVAR 0x1FFFFF
#define MAXREF 0x3FF

   /* Reference counting */
#define DECREF(n) if (bddnodes[n].refcou!=MAXREF && bddnodes[n].refcou>0) bddnodes[n].refcou--
#define INCREF(n) if (bddnodes[n].refcou<MAXREF) bddnodes[n].refcou++
#define DECREFp(n) if (n->refcou!=MAXREF && n->refcou>0) n->refcou--
#define INCREFp(n) if (n->refcou<MAXREF) n->refcou++
#define HASREF(n) (bddnodes[n].refcou > 0)

   /* Marking BDD nodes */

   /* POSSIBLY OBSOLETE */
#define MARKON   0x200000    /* Bit used to mark a node (1) */
#define MARKOFF  0x1FFFFF    /* - unmark */
#define MARKHIDE 0x1FFFFF

#define SETMARK(n)  (bddnodes[n].mark = 1)
#define UNMARK(n)   (bddnodes[n].mark = 0)
#define MARKED(n)   (bddnodes[n].mark)
#define SETMARKp(p) (p->mark = 1)
#define UNMARKp(p)  (p->mark = 0)
#define MARKEDp(p)  (p->mark)

   /* Hashfunctions */

/* Cantor pairing. Table and cache placement no longer use it (see below),
   but the reordering hash in reorder.c and the controls key in mtbdd.c,
   which is stored and compared, still do. */
#define PAIR(a,b)      ((unsigned int)((((unsigned int)a)+((unsigned int)b))*(((unsigned int)a)+((unsigned int)b)+((unsigned int)1))/((unsigned int)2)+((unsigned int)a)))

/* Hashes of 32-bit words for the operation caches (HASHn) and the unique
   table (HASHNODE). Two words are packed into one 64-bit word and multiplied
   by HASH_K0, whose halves are 2^32 over the golden ratio (first word) and
   over the plastic number (second word); other words (an op, a size_t
   parameter) get their own multipliers and are added. That sum is linear in
   the words, and regular key patterns then share slots: HASHn xor its two
   halves, which made MEDUSA's cache hit rates match a strong mixer's (the
   plain sum cost up to 2% more recursive calls). In the unique table the
   level changes in step with node ids and could cancel them in a sum, so
   HASHNODE xors it into the packed word before multiplying. One to three
   independent multiplications replace two chained Cantor pairings and a
   Fibonacci multiplication. */
#define HASH_K0 0xC13FA9A99E3779B9ULL
#define HASH_K1 0x91E10DA5C79E7B1DULL   /* 2^64 / plastic number^2 */
#define HASH_K2 0xC2B2AE3D27D4EB4FULL   /* xxHash64 prime 2 */
#define HASH_W2(a,b) ((((unsigned long long)(unsigned int)(a)) << 32) | (unsigned int)(b))
/* High half xor low half. Written in 64 bits: as a xor of two truncations,
   gcc recomputed the low half with extra 32-bit multiplications. */
#define HASH_FOLD(x) ((unsigned int)(((x) ^ ((x) << 32)) >> 32))
#define HASH1(a)         ((unsigned int)(a) * (unsigned int)HASH_K0)   /* = HASH2(a,0) */
#define HASH2(a,b)       HASH_FOLD(HASH_W2(a,b) * HASH_K0)
#define HASH3(a,b,c)     HASH_FOLD(HASH_W2(a,b) * HASH_K0 + (unsigned int)(c) * HASH_K1)
#define HASH4(a,b,c,d)   HASH_FOLD(HASH_W2(a,b) * HASH_K0 + HASH_W2(c,d) * HASH_K2)
#define HASH5(a,b,c,d,e) \
   HASH_FOLD(HASH_W2(a,b) * HASH_K0 + (unsigned int)(c) * HASH_K1 + HASH_W2(d,e) * HASH_K2)
#define HASHNODE(lvl,l,h) \
   ((unsigned int)(((HASH_W2(l,h) ^ (unsigned int)(lvl) * HASH_K1) * HASH_K0) >> 32))

/* Maps a hash from the macros above onto [0, n) without a division: the
   high half of its 64-bit product with n is the index (Lemire's fast range
   reduction). Only the high bits of the hash count, so the hash must be
   mixed; a bare node id would land every key in the first slots. */
#ifndef HASHRANGE
#define HASHRANGE(h, n) \
   ((unsigned int)(((unsigned long long)(unsigned int)(h) * (unsigned int)(n)) >> 32))
#endif


   /* Inspection of BDD nodes */
#define ISCONST(a) ((a) < 2)
#define ISNONCONST(a) ((a) >= 2)
#define ISONE(a)   ((a) == 1)
#define ISZERO(a)  ((a) == 0)
#define LEVEL(a)   (bddnodes[a].level)
#define LOW(a)     (bddnodes[a].low)
#define HIGH(a)    (bddnodes[a].high)
#define LEVELp(p)   ((p)->level)
#define LOWp(p)     ((p)->low)
#define HIGHp(p)    ((p)->high)
#define TERMINALTYPEp(p) ((p)->type)

   /* Stacking for garbage collector */
#define INITREF    bddrefstacktop = bddrefstack
/* Nested traverse/lockstep can hold more than 2 refs per variable level. */
#define PUSHREF(a) ((bddrefstacktop >= bddrefstackend) ? (fprintf(stderr, "bddrefstack overflow\n"), abort(), 0) : (*(bddrefstacktop++) = (a)))
#define READREF(a) *(bddrefstacktop-(a))
#define POPREF(a)  do { bddrefstacktop -= (a); if (bddrefstacktop < bddrefstack) { fprintf(stderr, "bddrefstack underflow\n"); abort(); } } while (0)

#define BDDONE 1
#define BDDZERO 0

#ifndef CLOCKS_PER_SEC
  /* Pass `CPPFLAGS=-DDEFAULT_CLOCK=1000' as an argument to ./configure
     to override this setting.  */
# ifndef DEFAULT_CLOCK
#  define DEFAULT_CLOCK 60
# endif
# define CLOCKS_PER_SEC DEFAULT_CLOCK
#endif

#define DEFAULTMAXNODEINC 50000

#define MIN(a,b) ((a) < (b) ? (a) : (b))
#define MAX(a,b) ((a) > (b) ? (a) : (b))
#define NEW(t,n) ( (t*)malloc(sizeof(t)*(n)) )


/*=== KERNEL PROTOTYPES ================================================*/

#ifdef CPLUSPLUS
extern "C" {
#endif

extern int    bdd_error(int);
extern int    bdd_makenode(unsigned int, int, int);
extern int    bdd_noderesize(int);
extern void   bdd_checkreorder(void);
extern void   bdd_mark(int);
extern void   bdd_mark_upto(int, int);
extern void   bdd_markcount(int, int*);
extern void   bdd_unmark(int);
extern void   bdd_unmark_upto(int, int);
extern void   bdd_register_pair(bddPair*);
extern int   *fdddec2bin(int, int);

extern int    bdd_operator_init(int);
extern void   bdd_operator_done(void);
extern int    bdd_operator_varresize(int);
extern void   bdd_operator_varchanged(void);
extern void   bdd_operator_reset(void);

extern int    mtbdd_operator_init(int);
extern void   mtbdd_operator_done(void);
extern void   mtbdd_operator_reset(void);

extern void   bdd_pairs_init(void);
extern void   bdd_pairs_done(void);
extern int    bdd_pairs_resize(int,int);
extern void   bdd_pairs_vardown(int);

extern void   bdd_fdd_init(void);
extern void   bdd_fdd_done(void);

extern void   bdd_reorder_init(void);
extern void   bdd_reorder_done(void);
extern int    bdd_reorder_ready(void);
extern void   bdd_reorder_auto(void);
extern int    bdd_reorder_vardown(int);
extern int    bdd_reorder_varup(int);

extern void   bdd_cpp_init(void);

#ifdef CPLUSPLUS
}
#endif

#endif /* _KERNEL_H */


/* EOF */
