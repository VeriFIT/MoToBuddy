#include "mtbdd.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The bits of a DOUBLEVAL payload. Terminals are hashed and compared by
 * these bits; memcpy avoids reading a double through an integer pointer. */
static uint64_t mtbdd_double_bits(const void *value)
{
   uint64_t bits;
   memcpy(&bits, value, sizeof bits);
   return bits;
}

int         mtbddTerminalUsed;     /* Number of allocated terminal values */
int         mtbddmaxTerminalSize;  /* Maximum allowed number of terminal values */
int         mtbddLastValueIndex;   /* Index of the "rightmost" free element */
mtbddValues mtbddterminalVals;     /* All of the terminal values */
domainTypes domaintype = -1;       /* Type of value in terminal nodes */
extern int  checkSameChildren;
int         mtbdd_apply_invalid_value_flag;
int mtbdd_operation_invalid_value_flag;

unsigned  (*customHash)(void *) = NULL;
int       (*customCompare)(void *, void *) = NULL;
void      (*customFree)(void *);

/* NODEHASH comes from mtbdd.h; it must match the kernel's. */
#define ISMTBDDLEAF(a) (ISTERMINAL(a) || ISCONST(a))

/* Hash the full controls vector (length controlNum+1: controls + target). */
static int mtbdd_controls_cachekey(size_t *controls, size_t controlNum)
{
   int key = (int)controlNum;
   size_t i;
   for (i = 0; i <= controlNum; i++)
      key = PAIR(key, (int)controls[i]);
   return key;
}

/* Release a temporary CUSTOM leaf value (apply reuse / maketerminal dedup).
 * freefun frees internal payload only; MoToBuddy always free()s the outer
 * pointer afterward (MoToMedusa freePimpl contract). */
static void mtbdd_release_temp_value(void *value, mtbdd_terminal_type type)
{
   mtbdd_terminal_free_function_t freefun;
   if (value == NULL) return;
   freefun = CUSTOMFREE(type);
   if (freefun)
      freefun(value);
   free(value);
}

/* Why an apply recursion is unwinding, or MTBDD_APPLY_RUNNING when it is not.
 * MTBDD_APPLY_MISMATCH: two terminals of different CUSTOM types met.
 * MTBDD_APPLY_FAILED: a leaf result could not be made into a terminal (no
 * compare function for its type, or mtbdd_maketerminal failed); see
 * mtbdd_leaf_result for what is reported.
 *
 * While the state is not MTBDD_APPLY_RUNNING the recursion only unwinds: it
 * visits no further pair, builds no node, and caches nothing, so no entry of
 * the apply cache depends on the leaf that is missing. The entry point
 * resets the state, reports BDD_TERMTYPE for a mismatch, and returns
 * bddfalse.
 *
 * No callback runs while the state is set (it is set after the error handler
 * and the free function have returned), so an apply started from an
 * operation, a GC hook, or the error handler always finds it clear and
 * cannot hide a failure of the apply around it. */
enum { MTBDD_APPLY_RUNNING = 0, MTBDD_APPLY_MISMATCH, MTBDD_APPLY_FAILED };
static int mtbdd_apply_abort = MTBDD_APPLY_RUNNING;
static mtbdd_terminal_type mtbdd_apply_mismatch_l, mtbdd_apply_mismatch_r;

/* Turns the value an apply callback returned at a leaf into a terminal.
 * Takes ownership of value. In the CUSTOM domain, a result equal to an
 * operand's value reuses that operand (r < 0 for unary operations) and sets
 * *reused. A constant operand has no value (valueL or valueR is NULL); it
 * is never reused, and the compare function is not called for it. On reuse
 * the caller returns the operand without caching, as before: downstream
 * code (MEDUSA's allocation counters) relies on the callback running again
 * for such results. In the other domains the value is copied into the
 * terminal, so the buffer is freed; there are no compare functions.
 *
 * A NULL value is the callback's way to ask for bddfalse. Every other
 * result that is not a terminal is a failure: mtbdd_apply_abort is set, so
 * that the caller unwinds without caching. The error is reported where it
 * happens, with two exceptions that report nothing new: an earlier error
 * is still set (bdd_makenode then returns 0), or no terminal domain is set
 * (mtbdd_maketerminal then returns -1). */
static BDD mtbdd_leaf_result(void *value, mtbdd_terminal_type type,
                             BDD l, void *valueL, BDD r, void *valueR,
                             int *reused)
{
   *reused = 0;
   if (value == NULL)
      return bddfalse;
   if (domaintype != CUSTOM) {
      BDD t = mtbdd_maketerminal(value, type);
      free(value);
      if (t < 2)
         mtbdd_apply_abort = MTBDD_APPLY_FAILED;
      return t;
   }
   mtbdd_terminal_compare_function_t cmp =
      type < (unsigned)mtbdd_terminal_type_number ? CUSTOMCOMPARE(type) : NULL;
   if (cmp == NULL) {
      printf("Missing custom compare for type %d.\n", type);
      bdd_error(BDD_OP);
      mtbdd_release_temp_value(value, type);
      mtbdd_apply_abort = MTBDD_APPLY_FAILED;
      return bddfalse;
   }
   if (valueL != NULL && cmp(value, valueL)) {
      mtbdd_release_temp_value(value, type);
      *reused = 1;
      return l;
   }
   if (valueR != NULL && cmp(value, valueR)) {
      mtbdd_release_temp_value(value, type);
      *reused = 1;
      return r;
   }
   {
      BDD t = mtbdd_maketerminal(value, type);
      if (t < 2)
         mtbdd_apply_abort = MTBDD_APPLY_FAILED;
      return t;
   }
}

/* Type of the terminal built from what an apply callback returned at the
 * leaves l and r (r < 0 for unary operations). The constants bddfalse and
 * bddtrue are leaves without a type: their nodes have no type field, and
 * the callback gets NULL for their value. The result takes the type of the
 * first operand that is a terminal. If every operand is a constant, there
 * is no type to take, and the result gets type 0, the first registered
 * type. */
static mtbdd_terminal_type mtbdd_leaf_result_type(BDD l, BDD r)
{
   if (!ISCONST(l))
      return bddnodes[l].type;
   if (r >= 0 && !ISCONST(r))
      return bddnodes[r].type;
   return 0;
}

int mtbdd_init(int initnodesize, int cs) {
   /* Checked here because the flag must not change while a session runs:
      bdd_init() would refuse the call, but a session started with bdd_init()
      would then continue in MTBDD mode. */
   if (bddrunning)
      return bdd_error(BDD_RUNNING);
   mtbdd = 1;
   int err = bdd_init(initnodesize, cs);
   if (err < 0)
      mtbdd = 0;   /* bdd_init can fail before reaching bdd_done(), which clears it */
   return err;
}


/* Takes back the value-table slot that mtbdd_insertvalue assigned, for a
 * terminal whose node could not be created. A CUSTOM value is released. */
static void mtbdd_removevalue(int index, mtbdd_terminal_type type)
{
   if (domaintype == CUSTOM) {
      mtbdd_release_temp_value(mtbddterminalVals.customPointers[index], type);
      mtbddterminalVals.customPointers[index] = NULL;
   }
   if (mtbdd_IndexStackPush(&mtbddterminalVals, index) == 0)
      mtbddTerminalUsed--;   /* see mtbdd_delete_terminal */
}

#ifndef NDEBUG
/* A new CUSTOM terminal must compare equal to itself, and a hash callback
 * must return the same value that selected its bucket. A violation is
 * reported through bdd_error(BDD_OP). The default handler exits, so a debug
 * build stops at the first violation. If the installed handler returns, the
 * terminal is stored as in a release build. Release builds skip this. */
static void mtbdd_check_new_terminal(void *value, mtbdd_terminal_type type,
                                    mtbdd_terminal_hash_function_t hashfun,
                                    unsigned hashed)
{
   /* Never NULL here: mtbdd_findterminal already rejected a missing compare. */
   mtbdd_terminal_compare_function_t cmp = CUSTOMCOMPARE(type);

   if (!cmp(value, value)) {
      fprintf(stderr,
              "Error: compare for MTBDD terminal type %u is not reflexive\n",
              type);
      bdd_error(BDD_OP);
   }
   if (hashfun != NULL && hashfun(value) != hashed) {
      fprintf(stderr,
              "Error: hash for MTBDD terminal type %u changed between calls\n",
              type);
      bdd_error(BDD_OP);
   }
}
#endif

/**
 * @brief Function creating terminal node.
 * 
 * @param value Pointer to the value to store in the terminal node
 * 
 * @warning All work is based on correctly set domaintype and when using CUSTOM,
 *          customCompare must be defined. Defining customHash will prevent 
 *          terminal nodes mapping to one list of synonyms.
 * 
 * @return ID of the created terminal node, or one of already existing and found.
 *         bddfalse after a reported error (no compare function for a CUSTOM
 *         type, BDD_MEMORY for the value table, no node left for the
 *         terminal) and for a NULL value; -1 in
 *         a domain without terminal support. No node is created in these
 *         cases. In the CUSTOM domain the value is then released, as it is
 *         for a duplicate.
 */
int mtbdd_maketerminal(void *value, mtbdd_terminal_type type) {
   if(value == NULL) {return 0;}
   BddNode *node;
   int foundTerminal;

   switch(domaintype){
      case INTVAL:
      case FLOATVAL:
      case UNSIGNEDVAL:
         return bdd_makenode(MAXLEVEL,  42 , *(unsigned*)value); // some placeholder for the high
      
      case LONGVAL:
         unsigned lowLong  = *(long*)value & 0xFFFFFFFF;
         unsigned highLong = (*(long*)value >> 32) & 0xFFFFFFFF;
         unsigned hashLong = NODEHASH(MAXLEVEL, lowLong, highLong);
         foundTerminal = mtbdd_findterminal(value, hashLong, type);
         if(foundTerminal != -1){return foundTerminal;}

         {
            int valIndex = mtbdd_insertvalue(value);
            if (valIndex < 0) {return bddfalse;} /* BDD_MEMORY, already reported */
            foundTerminal = bdd_makenode(MAXLEVEL, lowLong, highLong); // create new node
            if (foundTerminal < 2) {
               /* No node: bdd_makenode reported BDD_NODENUM, or an earlier
                * error is still set. Node 0 is the false constant. */
               mtbdd_removevalue(valIndex, type);
               return bddfalse;
            }
            node = &bddnodes[foundTerminal];
            /* Must use the slot from insertvalue — IndexStack may recycle holes,
             * so mtbddTerminalUsed-1 is not the assigned index after GC. */
            HIGHp(node) = valIndex;
            /* The low half only chose the hash bucket. It shares storage with
             * LOW, and LOW == -1 marks a free node, so a value whose low 32
             * bits are all ones (e.g. -1) looked like a freed node to
             * bdd_addref, the CHECK macros and garbage collection. Lookups
             * and rehashing use the value itself, not this field. */
            TERMINALTYPEp(node) = type;
         }

         return foundTerminal;

      case DOUBLEVAL:
         uint64_t doubleBits = mtbdd_double_bits(value);
         unsigned lowDouble  = (unsigned)(doubleBits & 0xFFFFFFFF);
         unsigned highDouble = (unsigned)((doubleBits >> 32) & 0xFFFFFFFF);
         unsigned hashDouble = NODEHASH(MAXLEVEL, lowDouble, highDouble);
         foundTerminal       = mtbdd_findterminal(value, hashDouble, type);
         if(foundTerminal != -1){return foundTerminal;}

         {
            int valIndex = mtbdd_insertvalue(value);
            if (valIndex < 0) {return bddfalse;} /* BDD_MEMORY, already reported */
            foundTerminal = bdd_makenode(MAXLEVEL, lowDouble, highDouble); // create new node
            if (foundTerminal < 2) {   /* see LONGVAL above */
               mtbdd_removevalue(valIndex, type);
               return bddfalse;
            }
            node = &bddnodes[foundTerminal];
            HIGHp(node) = valIndex;
            TERMINALTYPEp(node) = type;   /* see LONGVAL above */
         }
         
         return foundTerminal;
      case CUSTOM:
         unsigned custom = 42; // when no custom hash function is set, all terminals map to one list of synonyms
         mtbdd_terminal_hash_function_t hashfun = CUSTOMHASH(type);
         if(hashfun){custom = hashfun(value);}
         unsigned hash = NODEHASH(MAXLEVEL, custom, 42); // 42 is a placeholder
         foundTerminal = mtbdd_findterminal(value, hash, type);
         if(foundTerminal != -1){
            /* Duplicate: free the unused new value only (never the live stored one). */
            mtbdd_release_temp_value(value, type);
            return foundTerminal;
         }

#ifndef NDEBUG
         mtbdd_check_new_terminal(value, type, hashfun, custom);
#endif

         {
            int valIndex = mtbdd_insertvalue(value);
            if (valIndex < 0) {
               /* BDD_MEMORY, already reported. The value was not stored. */
               mtbdd_release_temp_value(value, type);
               return bddfalse;
            }
            foundTerminal = bdd_makenode(MAXLEVEL, custom, 42);
            if (foundTerminal < 2) {   /* see LONGVAL above */
               mtbdd_removevalue(valIndex, type);
               return bddfalse;
            }
            node = &bddnodes[foundTerminal];
            HIGHp(node) = valIndex;
         }
         TERMINALTYPEp(node) = type;
         /* refcou=0: collectable via mark-from-roots (same as LONG/DOUBLE).
          * MAXREF pinned every CUSTOM leaf forever and prevented mtbdd_delete_terminal. */
         node->refcou = 0;
         return foundTerminal;
      default:
         return -1;
   } 
   
}

/**
 * @brief Inserts value into table of values for terminal nodes.
 *
 * @param value Pointer to the value to store.
 * @return Assigned table index, or -1 on failure. After a failed allocation
 *         (BDD_MEMORY) the table and its counters are unchanged, so a later
 *         call can try again.
 */
int mtbdd_insertvalue(void *value){

   if(mtbddmaxTerminalSize == 0){
      mtbddLastValueIndex   = 0;
      mtbddterminalVals.top = NULL;
   }

   int index = -1;

   switch(domaintype){

      case DOUBLEVAL:
         if(mtbddmaxTerminalSize == 0){
            mtbddterminalVals.doubleValues = malloc(INITIAL_TERMINAL_SIZE*sizeof(double));
            if(mtbddterminalVals.doubleValues == NULL){
               bdd_error(BDD_MEMORY);
               return -1;
            }
            mtbddmaxTerminalSize = INITIAL_TERMINAL_SIZE;
         }
         if (mtbddTerminalUsed == mtbddmaxTerminalSize) {
            double* newPtr = realloc(mtbddterminalVals.doubleValues, mtbddmaxTerminalSize * 2 * sizeof(double));
            if (newPtr == NULL) {
               bdd_error(BDD_MEMORY); 
               return -1;   /* the old table stays valid */
            }
            mtbddterminalVals.doubleValues = newPtr; 
            mtbddmaxTerminalSize *= 2; 
         }

         index = mtbdd_IndexStackPop(&mtbddterminalVals);
         if(index == -1){index = mtbddLastValueIndex++;}
         /* memcpy, not =: lookup and rehash use these exact bits, and an
          * x87 copy quiets a signalling NaN on the way through. */
         memcpy(&mtbddterminalVals.doubleValues[index], value, sizeof(double));
         mtbddTerminalUsed++;
         break;

      case LONGVAL:
         if(mtbddmaxTerminalSize == 0){
            mtbddterminalVals.longValues = malloc(INITIAL_TERMINAL_SIZE*sizeof(long));
            if(mtbddterminalVals.longValues == NULL){
               bdd_error(BDD_MEMORY);
               return -1;
            }
            mtbddmaxTerminalSize = INITIAL_TERMINAL_SIZE;
         }
         if (mtbddTerminalUsed == mtbddmaxTerminalSize) {
            long* newPtr = realloc(mtbddterminalVals.longValues, mtbddmaxTerminalSize * 2 * sizeof(long));
            if (newPtr == NULL) {
               bdd_error(BDD_MEMORY); 
               return -1;   /* the old table stays valid */
            }
            mtbddterminalVals.longValues = newPtr; 
            mtbddmaxTerminalSize *= 2; 
         }

         index = mtbdd_IndexStackPop(&mtbddterminalVals);
         if(index == -1){index = mtbddLastValueIndex++;}
         mtbddterminalVals.longValues[index] = *(long*)value;
         mtbddTerminalUsed++;
         break;

      case CUSTOM:
         if(mtbddmaxTerminalSize == 0){
            mtbddterminalVals.customPointers = calloc(INITIAL_TERMINAL_SIZE,sizeof(void*));
            if(mtbddterminalVals.customPointers == NULL){
               bdd_error(BDD_MEMORY);
               return -1;
            }
            mtbddmaxTerminalSize = INITIAL_TERMINAL_SIZE;
         }
         if (mtbddTerminalUsed == mtbddmaxTerminalSize) {
            size_t old_size = mtbddmaxTerminalSize;

            void **newPtr = realloc(mtbddterminalVals.customPointers, mtbddmaxTerminalSize * 2 * sizeof(void*));
            if (newPtr == NULL) {
               bdd_error(BDD_MEMORY);
               return -1;
            }

            // Update the pointer and size AFTER successful realloc
            mtbddterminalVals.customPointers = newPtr;
            mtbddmaxTerminalSize *= 2;

            // Initialize the newly added portion to NULL
            // The new elements start from the 'old_size' index up to 'mtbddmaxTerminalSize - 1'
            for (size_t i = old_size; i < mtbddmaxTerminalSize; ++i) {
               mtbddterminalVals.customPointers[i] = NULL;
            } 
         }
         index = mtbdd_IndexStackPop(&mtbddterminalVals);
         if(index == -1){index = mtbddLastValueIndex++;}
         mtbddterminalVals.customPointers[index] = value;
         mtbddTerminalUsed++;
         break;
      default:
         return -1;
   }

   return index;
}

/**
 * @brief Looks for terminal node with the hash.
 * 
 * @param value Value to validate the node
 * @param hash  Calculated hash for the node
 * 
 * @return ID of the node representing the terminal if found, -1 otherwise
 */
int mtbdd_findterminal(void *value, unsigned hash, mtbdd_terminal_type type){
   int res = bddnodes[hash].hash;
   int count = 0;
   mtbdd_terminal_compare_function_t cmp = NULL;

   if (domaintype == CUSTOM) {
      cmp = CUSTOMCOMPARE(type);
      if (cmp == NULL) {
         printf("Error: No compare function defined for CUSTOM type %d\n", type);
         bdd_error(BDD_OP);
         return bddfalse;
      }
   }

   while(res != 0)
   {
      /* Hash buckets are shared with internal nodes; only terminals live at MAXLEVEL. */
      if (LEVEL(res) != MAXLEVEL) {
         res = bddnodes[res].next;
         continue;
      }
      unsigned index = bddnodes[res].index;
      if (index >= (unsigned)mtbddmaxTerminalSize) {
         res = bddnodes[res].next;
         continue;
      }
      switch(domaintype){
         case LONGVAL:
            if (*(long*)value == mtbddterminalVals.longValues[index]) {
               return res;
            }
            break;

         case DOUBLEVAL:
            /* Bits, not ==, so the compare agrees with the hash: -0.0 and
             * +0.0 hash apart and stay two terminals, and a NaN, never ==
             * to itself, would otherwise get a new terminal every time. */
            if (memcmp(value, &mtbddterminalVals.doubleValues[index],
                       sizeof(double)) == 0) {
               return res;
            }
            break;

         case CUSTOM:
            if (type == bddnodes[res].type &&
               cmp(value, mtbddterminalVals.customPointers[index])) {
               return res;
            }
            break;
         default:
            break;
      }
      count++;
      res = bddnodes[res].next;
   }
   return -1; // not found

}

/**
 * @brief Hashes of terminal nodes during rehash in gbc
 * 
 * As terminal nodes with values stored not directly in the node have a different way
 * of calculating hash for bddnodes table, this function encapsulates the logic.
 * 
 * @warning If the domaintype is CUSTOM, customHash must be defined
 * 
 * @param value Pointer to the value associated with the terminal
 * 
 * @return Calculated hash
 */
unsigned mtbdd_terminal_hash_gbc(void *value, mtbdd_terminal_type type){
   switch(domaintype){
      case LONGVAL:
         unsigned lowLong  = *(long*)value & 0xFFFFFFFF;
         unsigned highLong = (*(long*)value >> 32) & 0xFFFFFFFF;
         return NODEHASH(MAXLEVEL, lowLong, highLong);

      case DOUBLEVAL:
         uint64_t doubleBits = mtbdd_double_bits(value);
         unsigned lowDouble  = (unsigned)(doubleBits & 0xFFFFFFFF);
         unsigned highDouble = (unsigned)((doubleBits >> 32) & 0xFFFFFFFF);
         return NODEHASH(MAXLEVEL, lowDouble, highDouble);

      case CUSTOM: {
         mtbdd_terminal_hash_function_t hashfun = CUSTOMHASH(type);
         unsigned custom = 42;
         if (hashfun)
            custom = hashfun(value);
         return NODEHASH(MAXLEVEL, custom, 42);
      }
      default:
         return NODEHASH(MAXLEVEL, 42, 42);
   }
}


/* APPLY */

/* Report BDD_NOTTERMINAL for node (id id) when its terminal value is
 * asked for; returns NULL for the caller to pass on. The fields are read
 * through node, so a pointer outside the table is not re-indexed. */
static void *mtbdd_value_of_nonterminal(const BddNode *node, int id)
{
   printf("Error: trying to get terminal value of non-terminal node %d with level %d, high %d, low %d\n",
          id, node->level, node->high, node->low);
   bdd_error(BDD_NOTTERMINAL);
   return NULL;
}

/**
 * @brief Function to obtain pointer to the value associated with given terminal.
 * 
 * @param terminal ID of the terminal node
 * 
 * @return Pointer to the value; NULL for the constants 0 and 1, after
 *         reporting BDD_ILLBDD for an id outside the node table, and after
 *         reporting BDD_NOTTERMINAL for a node that is not a terminal
 */
void *mtbdd_getTerminalValue(BDD terminal){
   if (terminal < 0 || terminal >= bddnodesize) {
      bdd_error(BDD_ILLBDD);
      return NULL;
   }
   if(ISCONST(terminal)) {return NULL;}
   if(!ISTERMINAL(terminal))
      return mtbdd_value_of_nonterminal(&bddnodes[terminal], terminal);
    switch(domaintype){
        case INTVAL:
        case FLOATVAL:
        case UNSIGNEDVAL:
            return &bddnodes[terminal].intVal;
        case LONGVAL:
            return &mtbddterminalVals.longValues[bddnodes[terminal].index];
        case DOUBLEVAL:
            return &mtbddterminalVals.doubleValues[bddnodes[terminal].index];
        case CUSTOM:
            return mtbddterminalVals.customPointers[bddnodes[terminal].index];
        default:
            return NULL;
    }
}


/**
 * @brief Function to obtain pointer to the value associated with given terminal.
 * 
 * @param node Pointer to the terminal node
 * 
 * @return Pointer to the value; NULL after reporting BDD_NOTTERMINAL for a
 *         node that is not a terminal
 */
void *mtbdd_getvaluep(BddNode* node){

   if(LEVELp(node) != MAXLEVEL)
      return mtbdd_value_of_nonterminal(node, (int)(node - bddnodes));
    switch(domaintype){
        case INTVAL:
        case FLOATVAL:
        case UNSIGNEDVAL:
            return &(node->intVal);
        case LONGVAL:
            return &mtbddterminalVals.longValues[node->index];
        case DOUBLEVAL:
            return &mtbddterminalVals.doubleValues[node->index];
        case CUSTOM:
            return mtbddterminalVals.customPointers[node->index];
        default:
            return NULL;
    }
}

/* Type of a terminal; (mtbdd_terminal_type)-1 after reporting BDD_ILLBDD
 * for an id outside the node table. */
mtbdd_terminal_type mtbdd_get_terminal_type(BDD terminal) {
   if (terminal < 0 || terminal >= bddnodesize) {
      bdd_error(BDD_ILLBDD);
      return (mtbdd_terminal_type)-1;
   }
   return bddnodes[terminal].type;
}


/* Nonzero (and recorded) if l and r are terminals that apply must not mix.
 * The constant terminals stay compatible with every type. */
static int mtbdd_apply_types_clash(BDD l, BDD r,
                                   mtbdd_terminal_type tl,
                                   mtbdd_terminal_type tr)
{
   if (domaintype != CUSTOM || ISCONST(l) || ISCONST(r) || tl == tr)
      return 0;
   mtbdd_apply_abort = MTBDD_APPLY_MISMATCH;
   mtbdd_apply_mismatch_l = tl;
   mtbdd_apply_mismatch_r = tr;
   return 1;
}

/* Entry-point side: end an unwinding recursion. A mismatch is reported
 * here; a failed leaf is not reported again. */
static BDD mtbdd_apply_finish(BDD res, const char *who)
{
   int why = mtbdd_apply_abort;
   if (why == MTBDD_APPLY_RUNNING)
      return res;
   mtbdd_apply_abort = MTBDD_APPLY_RUNNING;
   if (why == MTBDD_APPLY_FAILED)
      return bddfalse;
   fprintf(stderr, "Error: %s on terminals of CUSTOM types %u and %u\n",
           who, mtbdd_apply_mismatch_l, mtbdd_apply_mismatch_r);
   bdd_error(BDD_TERMTYPE);
   return bddfalse;
}

/* Node of an apply result, or bddfalse when the recursion is unwinding. */
static BDD mtbdd_apply_node(int level, BDD low, BDD high)
{
   if (mtbdd_apply_abort)
      return bddfalse;
   return bdd_makenode(level, low, high);
}

static BDD mtbdd_apply_rec(BDD l, BDD r, void*(*op)(void*, void*));
static BDD mtbdd_apply_param_rec(BDD l, BDD r, void*(*op)(void*, void*, size_t), size_t param);
static BDD mtbdd_apply_unary_rec(BDD l, void*(*op)(void*));
static BDD mtbdd_apply_unary_param_rec(BDD l, void*(*op)(void*, size_t), size_t param);

BDD mtbdd_apply(BDD l, BDD r, void*(*op)(void*, void*)){
   CHECKa(l, bddfalse);
   CHECKa(r, bddfalse);

   if(op == NULL){
      printf("Error: NULL operation passed to mtbdd_apply.\n");
      bdd_error(BDD_OP);
      return bddfalse;
   }
   BDD res = mtbdd_apply_rec(l,r,op);

   return mtbdd_apply_finish(res, "mtbdd_apply");
}

static BDD mtbdd_apply_rec(BDD l, BDD r, void*(*op)(void*, void*)) {

    BddCacheData *entry;
    BDD res;

    if (mtbdd_apply_abort)
        return bddfalse;

    entry = BddCache_lookup(&mtbdd_cache_apply, HASH3(l,r,(int)(size_t)op)); // hash is calculated from ID of left, right BDD nodes and casted address of the operation
    if( BddCache_is_valid(&mtbdd_cache_apply, entry)
       && entry->a == l && entry->b == r && entry->c == (int)(size_t)op){
        return entry->r.res;
    }
    if(ISMTBDDLEAF(l) && ISMTBDDLEAF(r)){
        void *terminalValueL = mtbdd_getTerminalValue(l);
        void *terminalValueR = mtbdd_getTerminalValue(r);
        mtbdd_terminal_type terminalTypeL = mtbdd_get_terminal_type(l);
        mtbdd_terminal_type terminalTypeR = mtbdd_get_terminal_type(r);

        mtbdd_terminal_type decidingTerminalType = mtbdd_leaf_result_type(l, r);

        if (mtbdd_apply_types_clash(l, r, terminalTypeL, terminalTypeR))
            return bddfalse;   /* not cached; the entry point reports it */
        void *resultValue = op(terminalValueL,terminalValueR );
        int reused;
        res = mtbdd_leaf_result(resultValue, decidingTerminalType,
                                l, terminalValueL, r, terminalValueR, &reused);
        if (reused)
            return res;
        if (mtbdd_apply_abort)
            return bddfalse;   /* the leaf failed; nothing is cached */
    }
    else{
      if(LEVEL(l) == LEVEL(r)){
         PUSHREF(mtbdd_apply_rec(LOW(l), LOW(r), op));
         PUSHREF(mtbdd_apply_rec(HIGH(l), HIGH(r), op));
         res = mtbdd_apply_node(LEVEL(l), READREF(2), READREF(1));
      }
      else if(LEVEL(l) < LEVEL(r)){
            PUSHREF(mtbdd_apply_rec(LOW(l), r, op));
            PUSHREF(mtbdd_apply_rec(HIGH(l), r, op));
            res = mtbdd_apply_node(LEVEL(l), READREF(2), READREF(1));
      }
      else{
            PUSHREF(mtbdd_apply_rec(l, LOW(r), op));
            PUSHREF(mtbdd_apply_rec(l, HIGH(r), op));
            res = mtbdd_apply_node(LEVEL(r), READREF(2), READREF(1));
      }

      POPREF(2);
      if (mtbdd_apply_abort)
         return bddfalse;   /* a partial result must not be cached */
   }
   // add reference to cache
   BddCache_store(entry, &mtbdd_cache_apply, l, r, (int)(size_t)op, res);
   return res;
}

/**
 * @brief Binary apply operation for MTBDDs with an additional parameter.
 * @see mtbdd_apply
 * @param l Left-hand side MTBDD.
 * @param r Right-hand side MTBDD.
 * @param op User-defined binary operation on leaves that takes an additional parameter.
 * @param param Additional parameter to pass to the operation.
 * @return Result of the apply operation.
 */
BDD mtbdd_apply_param(BDD l, BDD r, void*(*op)(void*, void*, size_t), size_t param) {
   CHECKa(l, bddfalse);
   CHECKa(r, bddfalse);

   if(op == NULL){
      printf("Error: NULL operation passed to mtbdd_apply_param.\n");
      bdd_error(BDD_OP);
      return bddfalse;
   }
   BDD res = mtbdd_apply_param_rec(l,r,op,param);

   return mtbdd_apply_finish(res, "mtbdd_apply_param");
}

static BDD mtbdd_apply_param_rec(BDD l, BDD r, void*(*op)(void*, void*, size_t), size_t param) {

    BddCacheData *entry;
    BDD res;

    if (mtbdd_apply_abort)
        return bddfalse;

    entry = BddCache_lookup(&mtbdd_cache_apply,
       HASH5(l, r, (int)(size_t)op, CACHE_SIZE_T_LO(param), CACHE_SIZE_T_HI(param)));
    if( BddCache_is_valid(&mtbdd_cache_apply, entry)
       && entry->a == l && entry->b == r && entry->c == (int)(size_t)op
       && entry->d == CACHE_SIZE_T_LO(param) && entry->r2 == CACHE_SIZE_T_HI(param)){
        return entry->r.res;
    }
    if(ISMTBDDLEAF(l) && ISMTBDDLEAF(r)){
        void *terminalValueL = mtbdd_getTerminalValue(l);
        void *terminalValueR = mtbdd_getTerminalValue(r);
        mtbdd_terminal_type terminalTypeL = mtbdd_get_terminal_type(l);
        mtbdd_terminal_type terminalTypeR = mtbdd_get_terminal_type(r);

        mtbdd_terminal_type decidingTerminalType = mtbdd_leaf_result_type(l, r);

        if (mtbdd_apply_types_clash(l, r, terminalTypeL, terminalTypeR))
            return bddfalse;   /* not cached; the entry point reports it */
        void *resultValue = op(terminalValueL,terminalValueR, param);
        int reused;
        res = mtbdd_leaf_result(resultValue, decidingTerminalType,
                                l, terminalValueL, r, terminalValueR, &reused);
        if (reused)
            return res;
        if (mtbdd_apply_abort)
            return bddfalse;   /* the leaf failed; nothing is cached */
    }
    else{
      if(LEVEL(l) == LEVEL(r)){
         PUSHREF(mtbdd_apply_param_rec(LOW(l), LOW(r), op, param));
         PUSHREF(mtbdd_apply_param_rec(HIGH(l), HIGH(r), op, param));
         res = mtbdd_apply_node(LEVEL(l), READREF(2), READREF(1));
      }
      else if(LEVEL(l) < LEVEL(r)){
            PUSHREF(mtbdd_apply_param_rec(LOW(l), r, op, param));
            PUSHREF(mtbdd_apply_param_rec(HIGH(l), r, op, param));
            res = mtbdd_apply_node(LEVEL(l), READREF(2), READREF(1));
      }
      else{
            PUSHREF(mtbdd_apply_param_rec(l, LOW(r), op, param));
            PUSHREF(mtbdd_apply_param_rec(l, HIGH(r), op, param));
            res = mtbdd_apply_node(LEVEL(r), READREF(2), READREF(1));
      }

      POPREF(2);
      if (mtbdd_apply_abort)
         return bddfalse;   /* a partial result must not be cached */
   }
   // add reference to cache
   BddCache_store4_sizet(entry, &mtbdd_cache_apply, l, r, (int)(size_t)op, param, res);
   return res;
}


/**
 * @brief User-guarded binary apply operation for MTBDDs.
 *
 * This version of apply allows a user-defined operation `op` to decide whether
 * to short-circuit the recursion and return a custom result. This is useful
 * when recursion should be overridden based on context.
 *
 * @param l Left-hand side MTBDD.
 * @param r Right-hand side MTBDD.
 * @param op User-defined binary operation. Must also set FLAG_VALID_APPLY / FLAG_INVALID_APPLY.
 *
 * @warning The `op` function must properly handle terminals and construct valid terminal nodes.
 * @warning If both operands are terminals, the result of `op(l, r)` is used unconditionally.
 * 
 * @see mtbdd_apply_guarded_rec
 * @see mtbdd_apply
 * 
 * @return Result of guarded apply.
 */
BDD mtbdd_apply_guarded(BDD l, BDD r, BDD(*op)(BDD, BDD)) {
   CHECKa(l, bddfalse);
   CHECKa(r, bddfalse);

   if(op == NULL){
      printf("Error: NULL operation passed to mtbdd_apply_guarded.\n");
      bdd_error(BDD_OP);
      return bddfalse;
   }
   //INITREF;
   BDD res = mtbdd_apply_guarded_rec(l,r,op);

   return res;
}


BDD mtbdd_apply_guarded_rec(BDD l, BDD r, BDD(*op)(BDD, BDD)) {
   BddCacheData *entry;
   BDD res = op(l,r);
   if (APPLY_RESULT_VALID) {
      return res;
   }

   entry = BddCache_lookup(&mtbdd_cache_apply, HASH3(l,r,(int)(size_t)op)); // hash is calculated from ID of left, right BDD nodes and casted address of the operation
   if( BddCache_is_valid(&mtbdd_cache_apply, entry)
      && entry->a == l && entry->b == r && entry->c == (int)(size_t)op){
      return entry->r.res;
   }
   if(ISMTBDDLEAF(l) && ISMTBDDLEAF(r)){
      res = op(l, r);
   }
   else {
      if(LEVEL(l) == LEVEL(r)){
         PUSHREF(mtbdd_apply_guarded_rec(LOW(l), LOW(r), op));
         PUSHREF(mtbdd_apply_guarded_rec(HIGH(l), HIGH(r), op));
         res = bdd_makenode(LEVEL(l), READREF(2), READREF(1));
      }
      else if(LEVEL(l) < LEVEL(r)){
            PUSHREF(mtbdd_apply_guarded_rec(LOW(l), r, op));
            PUSHREF(mtbdd_apply_guarded_rec(HIGH(l), r, op));
            res = bdd_makenode(LEVEL(l), READREF(2), READREF(1));
      }
      else{
            PUSHREF(mtbdd_apply_guarded_rec(l, LOW(r), op));
            PUSHREF(mtbdd_apply_guarded_rec(l, HIGH(r), op));
            res = bdd_makenode(LEVEL(r), READREF(2), READREF(1));
      }

      POPREF(2);
   }
   // add reference to cache
   BddCache_store(entry, &mtbdd_cache_apply, l, r, (int)(size_t)op, res);
   return res;
}

BDD mtbdd_apply_guarded_param(BDD l, BDD r, BDD(*op)(BDD, BDD, size_t), size_t param) {
   CHECKa(l, bddfalse);
   CHECKa(r, bddfalse);

   if(op == NULL){
      printf("Error: NULL operation passed to mtbdd_apply_guarded_param.\n");
      bdd_error(BDD_OP);
      return bddfalse;
   }
   BDD res = mtbdd_apply_guarded_param_rec(l,r,op,param);

   return res;
}

BDD mtbdd_apply_guarded_param_rec(BDD l, BDD r, BDD(*op)(BDD, BDD, size_t), size_t param) {
   BddCacheData *entry;
   BDD res = op(l,r,param);
   if (APPLY_RESULT_VALID) {
      return res;
   }

   entry = BddCache_lookup(&mtbdd_cache_apply,
      HASH5(l, r, (int)(size_t)op, CACHE_SIZE_T_LO(param), CACHE_SIZE_T_HI(param)));
   if( BddCache_is_valid(&mtbdd_cache_apply, entry)
      && entry->a == l && entry->b == r && entry->c == (int)(size_t)op
      && entry->d == CACHE_SIZE_T_LO(param) && entry->r2 == CACHE_SIZE_T_HI(param)){
      return entry->r.res;
   }

   if(ISMTBDDLEAF(l) && ISMTBDDLEAF(r)){
      res = op(l, r, param);
   }
   else {
      if(LEVEL(l) == LEVEL(r)){
         PUSHREF(mtbdd_apply_guarded_param_rec(LOW(l), LOW(r), op, param));
         PUSHREF(mtbdd_apply_guarded_param_rec(HIGH(l), HIGH(r), op, param));
         res = bdd_makenode(LEVEL(l), READREF(2), READREF(1));
      }
      else if(LEVEL(l) < LEVEL(r)){
            PUSHREF(mtbdd_apply_guarded_param_rec(LOW(l), r, op, param));
            PUSHREF(mtbdd_apply_guarded_param_rec(HIGH(l), r, op, param));
            res = bdd_makenode(LEVEL(l), READREF(2), READREF(1));
      }
      else{
            PUSHREF(mtbdd_apply_guarded_param_rec(l, LOW(r), op, param));
            PUSHREF(mtbdd_apply_guarded_param_rec(l, HIGH(r), op, param));
            res = bdd_makenode(LEVEL(r), READREF(2), READREF(1));
      }

      POPREF(2);
   }
   // add reference to cache
   BddCache_store4_sizet(entry, &mtbdd_cache_apply, l, r, (int)(size_t)op, param, res);
   return res;
}

BDD mtbdd_apply_unary(BDD l, void*(*op)(void*)) {
   CHECKa(l, bddfalse);

   if (op == NULL) {
      printf("Error: NULL operation passed to mtbdd_apply_unary.\n");
      bdd_error(BDD_OP);
      return bddfalse;
   }
   //INITREF;
   BDD res = mtbdd_apply_unary_rec(l, op);
   return mtbdd_apply_finish(res, "mtbdd_apply_unary");
}

static BDD mtbdd_apply_unary_rec(BDD l, void*(*op)(void*)) {
    BddCacheData *entry;
    BDD res;

    if (mtbdd_apply_abort)
        return bddfalse;

    entry = BddCache_lookup(&mtbdd_cache_apply, HASH2(l, (int)(size_t)op));
    if ( BddCache_is_valid(&mtbdd_cache_apply, entry) && 
         entry->a == l && entry->b == -1 && entry->c == (int)(size_t)op) {
        return entry->r.res;
    }

    if (ISMTBDDLEAF(l)) {
        void *terminalValue = mtbdd_getTerminalValue(l);
        mtbdd_terminal_type terminalType = mtbdd_leaf_result_type(l, -1);
        void *resultValue = op(terminalValue);
        int reused;
        res = mtbdd_leaf_result(resultValue, terminalType,
                                l, terminalValue, -1, NULL, &reused);
        if (reused)
            return res;
        if (mtbdd_apply_abort)
            return bddfalse;   /* the leaf failed; nothing is cached */
    } else {
        PUSHREF(mtbdd_apply_unary_rec(LOW(l), op));
        PUSHREF(mtbdd_apply_unary_rec(HIGH(l), op));
        res = mtbdd_apply_node(LEVEL(l), READREF(2), READREF(1));
        POPREF(2);
        if (mtbdd_apply_abort)
            return bddfalse;   /* a partial result must not be cached */
    }

    BddCache_store(entry, &mtbdd_cache_apply, l, -1, (int)(size_t)op, res);
    return res;
}

BDD mtbdd_apply_unary_param(BDD l, void*(*op)(void*, size_t), size_t param) {
   CHECKa(l, bddfalse);

   if (op == NULL) {
      printf("Error: NULL operation passed to mtbdd_apply_unary_param.\n");
      bdd_error(BDD_OP);
      return bddfalse;
   }
   //INITREF;
   BDD res = mtbdd_apply_unary_param_rec(l, op, param);
   return mtbdd_apply_finish(res, "mtbdd_apply_unary_param");
}

static BDD mtbdd_apply_unary_param_rec(BDD l, void*(*op)(void*, size_t), size_t param) {
    BddCacheData *entry;
    BDD res;

    if (mtbdd_apply_abort)
        return bddfalse;

    entry = BddCache_lookup(&mtbdd_cache_apply,
       HASH4(l, (int)(size_t)op, CACHE_SIZE_T_LO(param), CACHE_SIZE_T_HI(param)));
    if ( BddCache_is_valid(&mtbdd_cache_apply, entry) && 
         entry->a == l && entry->b == CACHE_SIZE_T_LO(param) &&
         entry->c == (int)(size_t)op && entry->r2 == CACHE_SIZE_T_HI(param)) {
        return entry->r.res;
    }

    if (ISMTBDDLEAF(l)) {
        void *terminalValue = mtbdd_getTerminalValue(l);
        mtbdd_terminal_type terminalType = mtbdd_leaf_result_type(l, -1);
        void *resultValue = op(terminalValue, param);
        int reused;
        res = mtbdd_leaf_result(resultValue, terminalType,
                                l, terminalValue, -1, NULL, &reused);
        if (reused)
            return res;
        if (mtbdd_apply_abort)
            return bddfalse;   /* the leaf failed; nothing is cached */
    } else {
        PUSHREF(mtbdd_apply_unary_param_rec(LOW(l), op, param));
        PUSHREF(mtbdd_apply_unary_param_rec(HIGH(l), op, param));
        res = mtbdd_apply_node(LEVEL(l), READREF(2), READREF(1));
        POPREF(2);
        if (mtbdd_apply_abort)
            return bddfalse;   /* a partial result must not be cached */
    }

    BddCache_store_sizet_b(entry, &mtbdd_cache_apply, l, param, (int)(size_t)op, res);
    return res;
}

void mtbdd_delete_terminal(BddNode *terminal){
   if (terminal == NULL || terminal->level != MAXLEVEL)
      return;
   if (!DOMAIN_NOT_SHORT)
      return;

   switch(domaintype){

      case LONGVAL:
      case DOUBLEVAL:
         if (terminal->index >= (unsigned)mtbddmaxTerminalSize)
            return;
         /* A slot that could not be put on the stack stays counted as
          * used, so the table still grows before a new index runs past it. */
         if (mtbdd_IndexStackPush(&mtbddterminalVals,terminal->index) == 0)
            mtbddTerminalUsed--;
         return;

      case CUSTOM: {
         /* Free-list nodes have low == -1, which overlays type as 0xFFFFFFFF. */
         if (terminal->type >= (unsigned)mtbdd_terminal_type_number)
            return;
         if (terminal->index >= (unsigned)mtbddmaxTerminalSize)
            return;
         void *ptr = mtbddterminalVals.customPointers[terminal->index];
         if (ptr == NULL)
            return; /* already reclaimed */
         mtbdd_terminal_free_function_t freeterminal = CUSTOMFREE(terminal->type);
         /* freefun frees internal payload only; always free the outer pointer. */
         if (freeterminal)
            freeterminal(ptr);
         free(ptr);
         mtbddterminalVals.customPointers[terminal->index] = NULL;
         if (mtbdd_IndexStackPush(&mtbddterminalVals,terminal->index) == 0)
            mtbddTerminalUsed--;   /* see LONGVAL above */
         return;
      }

      default:
         return;
   }
}

/**
 * @brief Unary apply guarded by user with an additional argument.
 * 
 * Recursively applies a user-defined operation to each node of the MTBDD.
 * The user decides whether recursion should continue or stop by setting
 * the appropriate flag using FLAG_VALID_APPLY / FLAG_INVALID_APPLY.
 * 
 * @note This version is slightly less performant than mtbdd_apply_unary
 *       due to calls of `op` to every node and not checking cache first.
 * 
 * @warning The user MUST set the apply validity flag inside `op` using FLAG_VALID_APPLY / FLAG_INVALID_APPLY.
 * @warning When `op` is called on a terminal node, the returned result is always
 *          used and returned - even if the result is flagged as invalid. * 
 * @param l The MTBDD root.
 * @param op Unary operation function with recursion control.
 * @param arg User-defined optional argument passed to `op` (full size_t in cache key).
 * 
 * @return Resulting MTBDD.
 * 
 * @see mtbdd_apply_unary_guarded_rec
 * @see mtbdd_apply_unary
 */
BDD mtbdd_apply_unary_guarded(BDD l, BDD(*op)(BDD, void*), size_t arg) {
   CHECKa(l, bddfalse);

   if (op == NULL) {
      printf("Error: NULL operation passed to mtbdd_apply_unary_guarded.\n");
      bdd_error(BDD_OP);
      return bddfalse;
   }
   //INITREF;
   BDD res = mtbdd_apply_unary_guarded_rec(l, op, arg);
   return res;
}

/**
 * @brief Recursive logic of guarded unary apply with argument.
 *
 * @see mtbdd_apply_unary_guarded
 * 
 * @param l MTBDD to perform apply on.
 * @param op User-provided operation to apply.
 * @param arg Optional argument passed to op.
 * 
 * @return Root of a subtree after apply.
 */
BDD mtbdd_apply_unary_guarded_rec(BDD l, BDD(*op)(BDD, void*), size_t arg) {

   BddCacheData *entry;

   entry = BddCache_lookup(&mtbdd_cache_apply,
      HASH4(l, (int)(size_t)op, CACHE_SIZE_T_LO(arg), CACHE_SIZE_T_HI(arg)));


   if ( BddCache_is_valid(&mtbdd_cache_apply, entry) && 
      entry->a == l && entry->b == CACHE_SIZE_T_LO(arg) &&
      entry->c == (int)(size_t)op && entry->r2 == CACHE_SIZE_T_HI(arg)) {

      return entry->r.res;
   }


   BDD res = op(l, (void*)arg);

   // terminal case signalised by user
   if (APPLY_RESULT_VALID) {
      BddCache_store_sizet_b(entry, &mtbdd_cache_apply, l, arg, (int)(size_t)op, res);
      return res;
   }

   // terminal case even if user signals invalid
   // cannot call apply on LOW or HIGH of terminals
   if (ISTERMINAL(l) || ISCONST(l)) {
      return res;
   } else {
      PUSHREF(mtbdd_apply_unary_guarded_rec(LOW(l), op, arg));
      PUSHREF(mtbdd_apply_unary_guarded_rec(HIGH(l), op, arg));
      res = bdd_makenode(LEVEL(l), READREF(2), READREF(1));
      POPREF(2);
   }

   BddCache_store_sizet_b(entry, &mtbdd_cache_apply, l, arg, (int)(size_t)op, res);
   return res;
}

BDD mtbdd_set_decision(BDD f, BDD g, BDD h){
   LOW(f) = g;
   HIGH(f) = h;
   return f;
}

/**
 * @brief If-then-else: g where f is 1, h where f is 0.
 *
 * @param f Condition: a Boolean BDD (its only leaves are 0 and 1)
 * @param g MTBDD for the assignments where f is 1
 * @param h MTBDD for the assignments where f is 0
 *
 * @return The result; bddfalse after reporting BDD_ILLBDD for an id outside
 *         the node table, or when the recursion reaches a leaf of f other
 *         than 0 and 1. Such a leaf goes unnoticed where g and h agree
 *         below it: the result there is g without looking at f.
 */
static BDD mtbdd_ite_rec(BDD f, BDD g, BDD h);

BDD mtbdd_ite(BDD f, BDD g, BDD h){
   BDD res;

   CHECKa(f, bddfalse);
   CHECKa(g, bddfalse);
   CHECKa(h, bddfalse);

   res = mtbdd_ite_rec(f,g,h);
   if (res < 0) {
      bdd_error(BDD_ILLBDD);
      return bddfalse;
   }
   return res;
}

/* Recursion of mtbdd_ite. Returns -1, and caches nothing on the way up, if
 * f reaches a leaf other than 0 and 1: such a leaf has no children, its
 * LOW/HIGH hold a value index. */
static BDD mtbdd_ite_rec(BDD f, BDD g, BDD h){

   BddCacheData *entry;
   BDD res;
   int top;

   if (ISZERO(f))
      return h;
   if (ISONE(f))
      return g;
   if(g == h){
      return g;
   }
   if (ISTERMINAL(f))
      return -1;

   entry = BddCache_lookup(&mtbdd_cache_ite, HASH3(f,g,h));
   if(BddCache_is_valid(&mtbdd_cache_ite, entry) &&
      entry->a == f && entry->b == g && entry->c == h){
      return entry->r.res;
   }

   /* Split on the topmost variable of the three. f is an inner node here, so
    * that level is a variable's; an argument on it is an inner node too
    * (constants and leaves lie below every variable) and gives its children,
    * any other argument does not depend on the variable and is passed on. */
   top = LEVEL(f);
   if (LEVEL(g) < top)
      top = LEVEL(g);
   if (LEVEL(h) < top)
      top = LEVEL(h);

   res = mtbdd_ite_rec(LEVEL(f) == top ? LOW(f) : f,
                       LEVEL(g) == top ? LOW(g) : g,
                       LEVEL(h) == top ? LOW(h) : h);
   if (res < 0)
      return -1;
   PUSHREF(res);

   res = mtbdd_ite_rec(LEVEL(f) == top ? HIGH(f) : f,
                       LEVEL(g) == top ? HIGH(g) : g,
                       LEVEL(h) == top ? HIGH(h) : h);
   if (res < 0) {
      POPREF(1);
      return -1;
   }
   PUSHREF(res);

   res = bdd_makenode(top, READREF(2), READREF(1));
   POPREF(2);

   BddCache_store(entry, &mtbdd_cache_ite, f, g, h, res);
   return res;

}

/* INDEXSTACK */

/* Puts a free value-table index on the stack. Returns 0, or -1 after
 * reporting BDD_MEMORY; the index is then not on the stack and will not be
 * handed out again. */
int mtbdd_IndexStackPush(mtbddValues *vals, int index){
   mtbddIndexStackEl *new = (mtbddIndexStackEl*)malloc(sizeof(mtbddIndexStackEl));
   if(new == NULL){
      bdd_error(BDD_MEMORY);
      return -1;
   }

   new->index = index;
   new->next  = vals->top;
   vals->top  = new;
   return 0;
}

int mtbdd_IndexStackPop(mtbddValues *vals){
   
   if(vals->top == NULL){return -1;} // no extra index

   mtbddIndexStackEl *tmp = vals->top;
   int index = tmp->index;
   vals->top = tmp->next;
   free(tmp);
   return index;

}

void mtbdd_IndexStackFree(mtbddValues *vals){
   while(vals->top != NULL){
      mtbdd_IndexStackPop(vals);
   }
}

BDD mtbdd_operation(BDD operand, size_t *controls, size_t controlNum, BDD(*op)(size_t, BDD, BDD)) {
   CHECKa(operand, bddfalse);
   return mtbdd_operation_rec(operand, controls, controlNum, op);
}


BDD mtbdd_operation_rec(BDD operand, size_t* controls, size_t controlNum, BDD(*op)(size_t, BDD, BDD)) {
   CHECKa(operand, bddfalse); // sanity check
   if (operand == bdd_false()) { return bdd_false(); }
   if (op == NULL) {
      printf("Error: NULL operation passed to mtbdd_operation.\n");
      bdd_error(BDD_OP);
      return bddfalse;
   }

   size_t control = controls[0];
   int controls_key = mtbdd_controls_cachekey(controls, controlNum);
   
   BddCacheData *entry = BddCache_lookup(&mtbdd_cache_operation, HASH3(operand, controls_key, (int)(size_t)op));
   if (BddCache_is_valid(&mtbdd_cache_operation, entry) &&
      entry->a == operand && entry->b == controls_key && entry->c == (int)(size_t)op) {
      return entry->r.res;
   }

   BDD targetDD = operand;
   if (LEVEL(targetDD) > control || ISTERMINAL(targetDD) || ISCONST(targetDD)) {
      checkSameChildren = 0;
      PUSHREF(operand);
      targetDD = bdd_makenode(control, READREF(1), READREF(1));
      checkSameChildren = 1;
      POPREF(1);
   }

   BDD res;

   if (LEVEL(targetDD) == control && controlNum == 0) {
      /* Keep children alive across op()->apply/makenode GC (CUSTOM leaves are refcou=0). */
      PUSHREF(LOW(targetDD));
      PUSHREF(HIGH(targetDD));
      res = op(control, READREF(2), READREF(1));
      POPREF(2);
   }
   else if (LEVEL(targetDD) == control) {
      PUSHREF(LOW(targetDD));
      PUSHREF(mtbdd_operation_rec(HIGH(targetDD), controls + 1, controlNum - 1, op));
      res = bdd_makenode(control, READREF(2), READREF(1));
      POPREF(2);
   }
   else if (LEVEL(targetDD) < control) {
      BDD oldLow = LOW(targetDD);
      BDD oldHigh = HIGH(targetDD);
      PUSHREF(mtbdd_operation_rec(LOW(targetDD), controls, controlNum, op)); // low
      PUSHREF(mtbdd_operation_rec(HIGH(targetDD), controls, controlNum, op)); // high
      if (READREF(2) == oldLow &&
      READREF(1) == oldHigh) {
         res = targetDD; // no change
      } else {
         res = bdd_makenode(LEVEL(targetDD), READREF(2), 
         READREF(1));
      }
      POPREF(2);

   } else {
      res = targetDD;
   }
   BddCache_store(entry, &mtbdd_cache_operation, operand, controls_key, (int)(size_t)op, res);
   return res;
}

BDD mtbdd_operation_param(BDD operand, 
                        size_t *controls, 
                        size_t controlNum, 
                        BDD(*op)(size_t, BDD, BDD, size_t), 
                        size_t param) {
   CHECKa(operand, bddfalse);
   return mtbdd_operation_param_rec(operand, controls, controlNum, op, param);
}


BDD mtbdd_operation_param_rec(BDD operand, 
                           size_t* controls, 
                           size_t controlNum, 
                           BDD(*op)(size_t, BDD, BDD, size_t), 
                           size_t param) {
   CHECKa(operand, bddfalse); // sanity check
   if (operand == bdd_false()) { return bdd_false(); }
   if (op == NULL) {
      printf("Error: NULL operation passed to mtbdd_operation.\n");
      bdd_error(BDD_OP);
      return bddfalse;
   }

   size_t control = controls[0];
   int controls_key = mtbdd_controls_cachekey(controls, controlNum);
   
   BddCacheData *entry = BddCache_lookup(&mtbdd_cache_operation,
      HASH5(operand, controls_key, (int)(size_t)op,
            CACHE_SIZE_T_LO(param), CACHE_SIZE_T_HI(param)));
   if (BddCache_is_valid(&mtbdd_cache_operation, entry) &&
      entry->a == operand &&
      entry->b == controls_key &&
      entry->c == (int)(size_t)op &&
      entry->d == CACHE_SIZE_T_LO(param) &&
      entry->r2 == CACHE_SIZE_T_HI(param)) {
      return entry->r.res;
   }

   BDD targetDD = operand;
   if (LEVEL(targetDD) > control || ISTERMINAL(targetDD) || ISCONST(targetDD)) {
      checkSameChildren = 0;
      PUSHREF(operand);
      targetDD = bdd_makenode(control, READREF(1), READREF(1));
      checkSameChildren = 1;
      POPREF(1);
   }

   BDD res;

   if (LEVEL(targetDD) == control && controlNum == 0) {
      PUSHREF(LOW(targetDD));
      PUSHREF(HIGH(targetDD));
      res = op(control, READREF(2), READREF(1), param);
      POPREF(2);
   }
   else if (LEVEL(targetDD) == control) {
      PUSHREF(LOW(targetDD));
      PUSHREF(mtbdd_operation_param_rec(HIGH(targetDD), controls + 1, controlNum - 1, op, param));
      res = bdd_makenode(control, READREF(2), READREF(1));
      POPREF(2);
   }
   else if (LEVEL(targetDD) < control) {
      BDD oldLow = LOW(targetDD);
      BDD oldHigh = HIGH(targetDD);
      PUSHREF(mtbdd_operation_param_rec(LOW(targetDD), controls, controlNum, op, param)); // low
      PUSHREF(mtbdd_operation_param_rec(HIGH(targetDD), controls, controlNum, op, param)); // high
      if (READREF(2) == oldLow &&
      READREF(1) == oldHigh) {
         res = targetDD; // no change
      } else {
         res = bdd_makenode(LEVEL(targetDD), READREF(2), 
         READREF(1));
      }
      POPREF(2);

   } else {
      res = targetDD;
   }
   BddCache_store4_sizet(entry, &mtbdd_cache_operation, operand, controls_key, (int)(size_t)op, param, res);
   return res;
}

/**
 * @brief Extended version of mtbdd_operation allowing user-defined guarded recursion.
 * 
 * This function performs a recursive operation on an MTBDD, but first gives control
 * to a user-specified function `op` to decide whether to override the recursion.
 * 
 * If `op` sets the global flag `FLAG_VALID_OPERATION()`, the returned node is assumed
 * valid and returned immediately. Otherwise, normal recursion and caching proceed.
 * 
 * @param operand    The BDD to apply the operation to.
 * @param controls   Array of control variables, with the last entry being the target.
 * @param controlNum Number of control variables. If only the target is present, set to 0.
 * @param op         User-defined operation. Signature: BDD op(size_t var, BDD node)
 *                   The function receives the control/target variable index and the current node.
 *                   It must also explicitly set validity using FLAG_VALID_OPERATION() or FLAG_INVALID_OPERATION().
 * 
 * @warning Terminal or early-exit behavior must be handled within the user function.
 * @warning If FLAG_INVALID_OPERATION() is set, recursion proceeds regardless of returned node.
 * 
 * @return The resulting BDD after applying the guarded operation.
 */
BDD mtbdd_operation_guarded(BDD operand, size_t* controls, size_t controlNum, BDD(*op)(size_t, BDD)) {
   CHECKa(operand, bddfalse); // sanity check
   if (operand == bdd_false()) { return bdd_false(); }
   if (op == NULL) {
      printf("Error: NULL operation passed to mtbdd_operation_guarded.\n");
      bdd_error(BDD_OP);
      return bddfalse;
   }

   size_t control = controls[0];
   int controls_key = mtbdd_controls_cachekey(controls, controlNum);
   
   BDD res = op(control, operand); // check if recursion needed
   
   if (OPERATION_RESULT_VALID) { // recursion not needed
      return res; // return valid result
   }

   // continue recursion and general operation
   BddCacheData *entry = BddCache_lookup(&mtbdd_cache_operation, HASH3(operand, controls_key, (int)(size_t)op));
   if (BddCache_is_valid(&mtbdd_cache_operation, entry) &&
      entry->a == operand && entry->b == controls_key && entry->c == (int)(size_t)op) {
      return entry->r.res;
   }

   BDD targetDD = operand;
   if (LEVEL(targetDD) > control || ISTERMINAL(targetDD) || ISCONST(targetDD)) {
      checkSameChildren = 0;
      PUSHREF(operand);
      targetDD = bdd_makenode(control, READREF(1), READREF(1));
      POPREF(1);
      checkSameChildren = 1;
   }
   
   if (LEVEL(targetDD) == control && controlNum == 0) {
      PUSHREF(targetDD);
      res = op(control, READREF(1));
      POPREF(1);
      /* Collapse a redundant node, but only an internal one: the LOW and
         HIGH fields of a terminal hold its value bookkeeping, and when
         they happen to match the leaf was replaced by an unrelated node
         (usually the constant 0). */
      if (!ISCONST(res) && !ISTERMINAL(res) && HIGH(res) == LOW(res)) {
         res = LOW(res);
      }
   }
   else if (LEVEL(targetDD) == control) {
      PUSHREF(LOW(targetDD));
      BDD high = bdd_addref(mtbdd_operation_guarded(HIGH(targetDD), controls + 1, controlNum - 1, op));
      PUSHREF(high);
      res = bdd_makenode(control, READREF(2), READREF(1));
      POPREF(2);
      bdd_delref(high);
   }
   else if (LEVEL(targetDD) < control) {
      BDD oldLow = LOW(targetDD);
      BDD oldHigh = HIGH(targetDD);

      BDD low = bdd_addref(mtbdd_operation_guarded(LOW(targetDD), controls, controlNum, op));
      BDD high = bdd_addref(mtbdd_operation_guarded(HIGH(targetDD), controls, controlNum, op));

      if (low == oldLow && high == oldHigh) {
         res = targetDD; // no change
      } else {
         res = bdd_makenode(LEVEL(targetDD), low, high);
      }
      bdd_delref(low);
      bdd_delref(high);
   } else {
      res = targetDD;
   }

   BddCache_store(entry, &mtbdd_cache_operation, operand, controls_key, (int)(size_t)op, res);
   return res;
}

BDD mtbdd_cube2(int value, int width, BDD *variables, BDD leaf1, BDD leaf0)
{
    BDD result = leaf1; 

    for (int i = width - 1; i >= 0; i--) {
        int level = LEVEL(variables[i]);

        if (value & (1 << i)) {
            PUSHREF(result);
            result = bdd_makenode(level, leaf0, READREF(1));
            POPREF(1);
        } else {
            PUSHREF(result);
            result = bdd_makenode(level, READREF(1), leaf0);
            POPREF(1);
        }
    }
    return result;
}

size_t mtbdd_leaf_count(BDD mtbdd) {
   size_t count = mtbdd_leaf_count_fn(mtbdd);
   bdd_unmark(mtbdd);
   return count;
}

size_t mtbdd_leaf_count_fn(BDD mtbdd) {
   if (ISCONST(mtbdd)) return 0;
   if (MARKED(mtbdd)) return 0;
   SETMARK(mtbdd);
   if (ISTERMINAL(mtbdd)) return 1;
   return (mtbdd_leaf_count_fn(LOW(mtbdd)) + mtbdd_leaf_count_fn(HIGH(mtbdd)));
}