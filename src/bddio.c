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
  $Header: /cvsroot/buddy/buddy/src/bddio.c,v 1.1.1.1 2004/06/25 13:22:14 haimcohen Exp $
  FILE:  bddio.c
  DESCR: File I/O routines for BDD package
  AUTH:  Jorn Lind
  DATE:  (C) june 1997
*************************************************************************/
#include <string.h>
#include <stdlib.h>
#include <fcntl.h>
#include <assert.h>
#include <sys/stat.h>
#include "bdd.h"
#include "kernel.h"
#include <stdbool.h>
#include "mtbdd.h"
#include "evdd.h"
#include "evdd_kernel.h"
#include "evdd_value.h"


static void bdd_printset_rec(FILE *, int, int *);
static void bdd_fprintdot_rec(FILE*, BDD, void (*p)(BDD, FILE*));
static int  bdd_save_rec(FILE*, int);
static int  bdd_loaddata(FILE *);
static int  loadhash_get(int);
static void loadhash_add(int, int);
static int  loadhash_realloc();
static int  unresolved_realloc();
static void add_unresolved(int, int, int, int);
static void resolve_nodes(int *);
static bddfilehandler filehandler;

typedef struct s_LoadHash
{
   int key;
   int data;
   int first;
   int next;
} LoadHash;

typedef struct unresolved_node{
   int key;
   int high;
   int low;
   int var;
}unresolved_node;

typedef enum{
   BDD_TYPE_UNKNOWN = 0,
   BDD_TYPE_BDD = 1
} BDDType;

#define LH_INIT_VALUE           1000    // initial size of the hash table
#define LH_INIT_REALLOC_FACTOR  0.75

static LoadHash *lh_table;
static int       lh_freepos;
static int       lh_nodenum        = LH_INIT_VALUE;    // current size of the hashtable (if not specified, LH_INIT_VALUE)
static float     lh_realloc_factor = LH_INIT_REALLOC_FACTOR; // if nodenum is known,changes to 1 (realloc propably won't be necessary)
static int       lh_count          = 0; // current number of nodes in hashtable
static unresolved_node *un_nodes   = NULL;
static int       unresolved        = 0;
static int       unresolved_size   = LH_INIT_VALUE;

/*=== PRINTING ========================================================*/


/*
NAME    {* bdd\_file\_hook *}
SECTION {* kernel *}
SHORT   {* Specifies a printing callback handler *}
PROTO   {* bddfilehandler bdd_file_hook(bddfilehandler handler) *}
DESCR   {* A printing callback handler for use with BDDs is used to
           convert the BDD variable number into something readable by the
	   end user. Typically the handler will print a string name
	   instead of the number. A handler could look like this:
	   \begin{verbatim}
void printhandler(FILE *o, int var)
{
   extern char **names;
   fprintf(o, "%s", names[var]);
}
\end{verbatim}

           \noindent
           The handler can then be passed to BuDDy like this:
	   {\tt bdd\_file\_hook(printhandler)}.

	   No default handler is supplied. The argument {\tt handler} may be
	   NULL if no handler is needed. *}
RETURN  {* The old handler *}
ALSO    {* bdd\_printset, bdd\_strm\_hook, fdd\_file\_hook *}
*/
bddfilehandler bdd_file_hook(bddfilehandler handler)
{
   bddfilehandler old = filehandler;
   filehandler = handler;
   return old;
}


/*
NAME    {* bdd\_printall *}
EXTRA   {* bdd\_fprintall *}
SECTION {* fileio *}
SHORT   {* prints all used entries in the node table *}
PROTO   {* void bdd_printall(void)
void bdd_fprintall(FILE* ofile) *}
DESCR   {* Prints to either stdout or the file {\tt ofile} all the used
           entries in the main node table. The format is:
	   \begin{Ill}
  	     {\tt [Nodenum] Var/level Low High}
	   \end{Ill}
	   Where {\tt Nodenum} is the position in the node table and level
	   is the position in the current variable order. *}
ALSO    {* bdd\_printtable, bdd\_printset, bdd\_printdot *}
*/
void bdd_printall(void)
{
   bdd_fprintall(stdout);
}


void bdd_fprintall(FILE *ofile)
{
   int n;

   for (n=0 ; n<bddnodesize ; n++)
   {
      if (LOW(n) != -1)
      {
	 fprintf(ofile, "[%5d - %2d] ", n, bddnodes[n].refcou);
	 if (filehandler)
	    filehandler(ofile, bddlevel2var[LEVEL(n)]);
	 else
	    fprintf(ofile, "%3d", bddlevel2var[LEVEL(n)]);

	 fprintf(ofile, ": %3d", LOW(n));
	 fprintf(ofile, " %3d", HIGH(n));
	 fprintf(ofile, "\n");
      }
   }
}


/*
NAME    {* bdd\_printtable *}
EXTRA   {* bdd\_fprinttable *}
SECTION {* fileio *}
SHORT   {* prints the node table entries used by a BDD *}
PROTO   {* void bdd_printtable(BDD r)
void bdd_fprinttable(FILE* ofile, BDD r) *}
DESCR   {* Prints to either stdout or the file {\tt ofile} all the entries
           in the main node table used by {\tt r}. The format is:
	   \begin{Ill}
  	     {\tt [Nodenum] Var/level :  Low High}
	   \end{Ill}
	   Where {\tt Nodenum} is the position in the node table and level
	   is the position in the current variable order. *}
ALSO    {* bdd\_printall, bdd\_printset, bdd\_printdot *}
*/
void bdd_printtable(BDD r)
{
   bdd_fprinttable(stdout, r);
}


void bdd_fprinttable(FILE *ofile, BDD r)
{
   BddNode *node;
   int n;

   fprintf(ofile, "ROOT: %d\n", r);
   if (r < 2)
      return;

   bdd_mark(r);

   for (n=0 ; n<bddnodesize ; n++)
   {
      if (MARKED(n))
      {
	 node = &bddnodes[n];

	 UNMARKp(node);

	 fprintf(ofile, "[%5d] ", n);
	 if (filehandler)
	    filehandler(ofile, bddlevel2var[LEVELp(node)]);
	 else
	    fprintf(ofile, "%3d", bddlevel2var[LEVELp(node)]);

	 fprintf(ofile, ": %3d", LOWp(node));
	 fprintf(ofile, " %3d", HIGHp(node));
	 fprintf(ofile, "\n");
      }
   }
}


/*
NAME    {* bdd\_printset *}
EXTRA   {* bdd\_fprintset *}
SECTION {* fileio *}
SHORT   {* prints the set of truth assignments specified by a BDD *}
PROTO   {* bdd_printset(BDD r)
bdd_fprintset(FILE* ofile, BDD r) *}
DESCR   {* Prints all the truth assignments for {\tt r} that would yield
           it true. The format is:
	   \begin{Ill}
	     {\tt < $x_{1,1}:c_{1,1},\ldots,x_{1,n_1}:c_{1,n_1}$ >\\
	          < $x_{2,1}:c_{2,1},\ldots,x_{2,n_2}:c_{2,n_2}$ >\\
		  $\ldots$ \\
	          < $x_{N,1}:c_{N,1},\ldots,x_{N,n_3}:c_{N,n_3}$ > }
	   \end{Ill}
	   Where the $x$'s are variable numbers (and the position in the
	   current order) and the $c$'s are the
	   possible assignments to these. Each set of brackets designates
	   one possible assignment to the set of variables that make up the
	   BDD. All variables not shown are don't cares. It is possible to
	   specify a callback handler for printing of the variables using
	   {\tt bdd\_file\_hook} or {\tt bdd\_strm\_hook}. *}
ALSO    {* bdd\_printall, bdd\_printtable, bdd\_printdot, bdd\_file\_hook, bdd\_strm\_hook *}
*/
void bdd_printset(BDD r)
{
   bdd_fprintset(stdout, r);
}


void bdd_fprintset(FILE *ofile, BDD r)
{
   int *set;

   if (r < 2)
   {
      fprintf(ofile, "%s", r == 0 ? "F" : "T");
      return;
   }

   if ((set=(int *)malloc(sizeof(int)*bddvarnum)) == NULL)
   {
      bdd_error(BDD_MEMORY);
      return;
   }

   memset(set, 0, sizeof(int) * bddvarnum);
   bdd_printset_rec(ofile, r, set);
   free(set);
}


static void bdd_printset_rec(FILE *ofile, int r, int *set)
{
   int n;
   int first;

   if (r == 0)
      return;
   else
   if (r == 1)
   {
      fprintf(ofile, "<");
      first = 1;

      for (n=0 ; n<bddvarnum ; n++)
      {
	 if (set[n] > 0)
	 {
	    if (!first)
	       fprintf(ofile, ", ");
	    first = 0;
	    if (filehandler)
	       filehandler(ofile, bddlevel2var[n]);
	    else
	       fprintf(ofile, "%d", bddlevel2var[n]);
	    fprintf(ofile, ":%d", (set[n]==2 ? 1 : 0));
	 }
      }

      fprintf(ofile, ">");
   }
   else
   {
      set[LEVEL(r)] = 1;
      bdd_printset_rec(ofile, LOW(r), set);

      set[LEVEL(r)] = 2;
      bdd_printset_rec(ofile, HIGH(r), set);

      set[LEVEL(r)] = 0;
   }
}


/*
NAME    {* bdd\_printdot *}
EXTRA   {* bdd\_fprintdot *}
SECTION {* fileio *}
SHORT   {* prints a description of a BDD in DOT format *}
PROTO   {* void bdd_printdot(BDD r)
int bdd_fnprintdot(char* fname, BDD r)
void bdd_fprintdot(FILE* ofile, BDD r) *}
DESCR   {* Prints a BDD in a format suitable for use with the graph
           drawing program DOT to either stdout, a designated file
	   {\tt ofile} or the file named by {\tt fname}. In the last case
	   the file will be opened for writing, any previous contents
	   destroyed and then closed again. *}
ALSO    {* bdd\_printall, bdd\_printtable, bdd\_printset *}
*/
void bdd_printdot(BDD r, void (*print)(BDD, FILE*))
{
   bdd_fprintdot(stdout, r, print);
}


int bdd_fnprintdot(char *fname, BDD r, void (*p)(BDD, FILE*))
{
   FILE *ofile = fopen(fname, "w");
   if (ofile == NULL)
      return bdd_error(BDD_FILE);
   bdd_fprintdot(ofile, r, p);
   fclose(ofile);
   return 0;
}


void bdd_fprintdot(FILE* ofile, BDD r, void (*p)(BDD, FILE*))
{
   fprintf(ofile, "digraph G {\n");
   fprintf(ofile, "0 [shape=box, label=\"0\", style=filled, shape=box, height=0.3, width=0.3];\n");
   fprintf(ofile, "1 [shape=box, label=\"1\", style=filled, shape=box, height=0.3, width=0.3];\n");

   bdd_fprintdot_rec(ofile, r, p);

   fprintf(ofile, "}\n");

   bdd_unmark(r);
}


static void bdd_fprintdot_rec(FILE* ofile, BDD r, void (*p)(BDD, FILE*))
{
   if (ISCONST(r)){
      return;}
   if (MARKED(r)) {
      return;
   }

   fprintf(ofile, "%d [label=\"", r);
      if (ISTERMINAL(r)) {         
         p(r, ofile);
         fprintf(ofile, "\",shape=box];\n");
   } else {
         if (filehandler)
            filehandler(ofile, bddlevel2var[LEVEL(r)]);
         else
            fprintf(ofile, "%d", bddlevel2var[LEVEL(r)]);
            
         fprintf(ofile, "\"];\n");
         fprintf(ofile, "%d -> %d [style=dotted];\n", r, LOW(r));
         fprintf(ofile, "%d -> %d [style=filled];\n", r, HIGH(r));
         
         SETMARK(r);

         bdd_fprintdot_rec(ofile, LOW(r), p);
         bdd_fprintdot_rec(ofile, HIGH(r), p);
   }

}

void buddy_mtbdd_fprintdot(FILE* ofile, BDD r)
{
   fprintf(ofile, "digraph G {\n");
   fprintf(ofile, "invisible [shape=point, width=0, label=\"\"];");
   fprintf(ofile, "invisible -> %d [style=solid];", r);
   buddy_mtbdd_fprintdot_rec(ofile, r);

   fprintf(ofile, "}\n");

   bdd_unmark(r);
}

void buddy_mtbdd_fprintdot_rec(FILE* ofile, BDD r) {
   if (ISCONST(r)) {
      fprintf(ofile, "%d [shape=box, label=\"%d\", style=filled, shape=box, height=0.3, width=0.3];\n", r,r);
      return;
   }
   if (MARKED(r)) {
      return;
   }

   fprintf(ofile, "%d [label=\"", r);
   if (ISTERMINAL(r)) {  
         mtbdd_terminal_type type = mtbdd_get_terminal_type(r);
         void *terminal_val = mtbdd_getTerminalValue(r);
         // if buffer is too small, user function should reallocate it and free the original
         size_t buff_size = 128;
         char *buff = (char*)malloc(buff_size);
         mtbdd_terminal_to_str_function_t toStrFun = CUSTOMTOSTR(type);
         if (toStrFun == NULL) {
            printf("Missing custom to-string function for terminal type %d.\n", type);
            bdd_error(BDD_OP);
         }
         buff = toStrFun(terminal_val, buff, buff_size);
         fprintf(ofile, "%s", buff);
         fprintf(ofile, "\", style=filled,shape=box];\n");
         free(buff);
         SETMARK(r);
   } else {
         if (filehandler)
            filehandler(ofile, bddlevel2var[LEVEL(r)]);
         else
            fprintf(ofile, "%d", bddlevel2var[LEVEL(r)]);
            
         fprintf(ofile, "\"];\n");
         fprintf(ofile, "%d -> %d [style=dashed];\n", r, LOW(r));
         fprintf(ofile, "%d -> %d [style=filled];\n", r, HIGH(r));
         
         SETMARK(r);

         buddy_mtbdd_fprintdot_rec(ofile, LOW(r));
         buddy_mtbdd_fprintdot_rec(ofile, HIGH(r));
   }

}


/*=== EVDD DOT =========================================================*/

static void evdd_fprint_value_id(FILE *ofile, evdd_value_id id)
{
   char *buf;
   size_t bufsz = 128;
   evdd_value_type t;
   evdd_value_to_str_function_t tostr;

   if (id == EVDD_VALUE_ZERO) {
      fputs("0", ofile);
      return;
   }

   t = evdd_value_get_type(id);
   tostr = EVDDVALUETOSTR(t);
   if (tostr == NULL || evdd_value_get(id) == NULL) {
      fprintf(ofile, "v%u", (unsigned)id);
      return;
   }

   buf = (char *)malloc(bufsz);
   if (buf == NULL) {
      fprintf(ofile, "v%u", (unsigned)id);
      return;
   }
   buf = tostr(evdd_value_get(id), buf, bufsz);
   fputs(buf ? buf : "?", ofile);
   free(buf);
}

/** Skip edge when hide_zeros and weight is zero. */
static int evdd_dot_hide_edge(int hide_zeros, evdd_value_id w, int child)
{
   (void)child;
   if (!hide_zeros)
      return 0;
   return evdd_value_is_zero(w);
}

static void evdd_fprintdot_rec(FILE *ofile, int node, int hide_zeros)
{
   int low, high;
   evdd_value_id wlow, whigh;

   if (EVDDISCONST(node) || EVDDISFREE(node) || EVDDMARKED(node))
      return;

   low = EVDDLOW(node);
   high = EVDDHIGH(node);
   wlow = EVDDWLOW(node);
   whigh = EVDDWHIGH(node);

   fprintf(ofile, "%d [label=\"%u\"];\n", node, EVDDLEVEL(node));

   if (!evdd_dot_hide_edge(hide_zeros, wlow, low)) {
      fprintf(ofile, "%d -> %d [style=dashed, label=\"", node, low);
      evdd_fprint_value_id(ofile, wlow);
      fprintf(ofile, "\"];\n");
   }
   if (!evdd_dot_hide_edge(hide_zeros, whigh, high)) {
      fprintf(ofile, "%d -> %d [style=solid, label=\"", node, high);
      evdd_fprint_value_id(ofile, whigh);
      fprintf(ofile, "\"];\n");
   }

   EVDDSETMARK(node);
   if (!evdd_dot_hide_edge(hide_zeros, wlow, low))
      evdd_fprintdot_rec(ofile, low, hide_zeros);
   if (!evdd_dot_hide_edge(hide_zeros, whigh, high))
      evdd_fprintdot_rec(ofile, high, hide_zeros);
}

void evdd_fprintdot(FILE *ofile, EVDD root, int hide_zeros)
{
   if (!evddrunning || ofile == NULL)
      return;

   fprintf(ofile, "digraph G {\n");
   fprintf(ofile,
           "%d [shape=box, label=\"1\", style=filled, height=0.3, "
           "width=0.3];\n",
           EVDD_TRUE_NODE);
   fprintf(ofile, "root [shape=point, width=0.0, label=\"\"];\n");

   if (!evdd_dot_hide_edge(hide_zeros, root.w, root.node)) {
      fprintf(ofile, "root -> %d [label=\"", root.node);
      evdd_fprint_value_id(ofile, root.w);
      fprintf(ofile, "\"];\n");
      evdd_fprintdot_rec(ofile, root.node, hide_zeros);
      evdd_unmark(root.node);
   }

   fprintf(ofile, "}\n");
}

void evdd_printdot(EVDD root, int hide_zeros)
{
   evdd_fprintdot(stdout, root, hide_zeros);
}

int evdd_fnprintdot(char *fname, EVDD root, int hide_zeros)
{
   FILE *ofile;

   if (fname == NULL)
      return bdd_error(BDD_FILE);
   ofile = fopen(fname, "w");
   if (ofile == NULL)
      return bdd_error(BDD_FILE);
   evdd_fprintdot(ofile, root, hide_zeros);
   fclose(ofile);
   return 0;
}


/*=== SAVE =============================================================*/

/*
NAME    {* bdd\_save *}
EXTRA   {* bdd\_fnsave *}
SECTION {* fileio *}
SHORT   {* saves a BDD to a file *}
PROTO   {* int bdd_fnsave(char *fname, BDD r)
int bdd_save(FILE *ofile, BDD r) *}
DESCR   {* Saves the nodes used by {\tt r} to either a file {\tt ofile}
           which must be opened for writing or to the file named {\tt fname}.
	   In the last case the file will be truncated and opened for
	   writing. *}
ALSO    {* bdd\_load *}
RETURN  {* Zero on succes, otherwise an error code from {\tt bdd.h}. *}
*/
int bdd_fnsave(char *fname, BDD r, char *bddname, char *bddtype)
{
   FILE *ofile;
   int ok;

   if ((ofile=fopen(fname,"w")) == NULL)
      return bdd_error(BDD_FILE);
   fprintf(ofile, "@%s\n%%Name %s\n", bddtype, bddname);
   ok = bdd_save(ofile, r);
   fclose(ofile);
   return ok;
}


int bdd_save(FILE *ofile, BDD r)
{
   int err, n=0;

   if (r < 2)
   {
      fprintf(ofile, "%%Vars 0\n%%Nodes 0\n%%Root %d\n", r);
      return 0;
   }

   bdd_markcount(r, &n);
   bdd_unmark(r);
   fprintf(ofile, "%%Vars %d\n%%Nodes %d\n%%Root %d\n", bddvarnum, n, r);

   fprintf(ofile, "%%Ordering ");
   for (n=0 ; n<bddvarnum ; n++)
      fprintf(ofile, "%d ", bddvar2level[n]);
   fprintf(ofile, "\n");

   err = bdd_save_rec(ofile, r);
   bdd_unmark(r);

   return err;
}


static int bdd_save_rec(FILE *ofile, int root)
{
   BddNode *node = &bddnodes[root];
   int err;

   if (root < 2)
      return 0;

   if (MARKEDp(node))
      return 0;
   SETMARKp(node);

   if ((err=bdd_save_rec(ofile, LOWp(node))) < 0)
      return err;
   if ((err=bdd_save_rec(ofile, HIGHp(node))) < 0)
      return err;

   fprintf(ofile, "%d[%d] %d %d\n",
	   root, bddlevel2var[LEVELp(node)], LOWp(node), HIGHp(node));

   return 0;
}


/*=== LOAD =============================================================*/

/*
NAME    {* bdd\_load *}
EXTRA   {* bdd\_fnload *}
SECTION {* fileio *}
SHORT   {* loads a BDD from a file *}
PROTO   {* int bdd_fnload(char *fname, BDD *r)
int bdd_load(FILE *ifile, BDD *r) *}
DESCR   {* Loads a BDD from a file into the BDD pointed to by {\tt r}.
           The file can either be the file {\tt ifile} which must be opened
	   for reading or the file named {\tt fname} which will be opened
	   automatically for reading.

      The input file consists of these mandatory parts:

      @TYPE                  (where TYPE represents type of the bdd representation, marks the start of representation)
      %Name name
      %Vars v                (where v is the number of variables)
      %Nodes n               (where n is the number of nodes)
      %Root r                (where r is the id number of the root (0/1 if constant))

      %Ordering a0 a1 ... av (where a0...av are variable numbers in their ordering, this part is not mandatory if v=n=0 -> constant)     

      Now the representation of each node follows:

      id[var] low high       (where id is id number of the node, var is the variable number, low and high are ids of low and high children)

      Representation can include comments which will be ignored, starting with # until the end of line.

	   The nodes {\it must} be saved in a order such that any low or
	   high node must be defined before it is mentioned. *}
ALSO    {* bdd\_save *}
RETURN  {* Zero on succes, otherwise an error code from {\tt bdd.h}. *}
*/
int bdd_fnload(char *fname, BDD *root)
{
   FILE *ifile;
   int ok;

   *root = 0;
   if ((ifile=fopen(fname,"r")) == NULL)
      return bdd_error(BDD_FILE);

   ok = bdd_load(ifile, root);
   fclose(ifile);
   return ok;
}

int parseInt(char *token) {
    char *endptr;
    int value = strtol(token, &endptr, 10);
    return (*endptr != '\0' && *endptr != '\n') ? -1 : value;
}

int bdd_load(FILE *ifile, BDD *root)
{
   bool nameR = false, typeR = false, varsR = false, nodesR = false;
   bool rootR = false, orderR = false;
   int n, vnum = 0, tmproot, type; // TODO store type somewhere better
   int fileroot = 0;   /* %Root; stored in *root only once the load succeeds */
   char *line = NULL;
   size_t lineSize = 0;

   char name[20]   = ""; // TODO store somewhere better
   char *token;
   bool started = false;
   char *convCheck; // char that will be leftover after converting, can signal error
   /* The loader keeps its hash table and unresolved-node bookkeeping in
      statics; start every load from a clean slate and never leave the
      caller's root undefined on an error return. */
   *root = 0;
   lh_count = 0;
   lh_freepos = 0;
   lh_nodenum = LH_INIT_VALUE;   /* a file without %Nodes must not inherit the last file's count */
   unresolved = 0;
   while(!orderR)
   {
      if(getline(&line, &lineSize, ifile) == -1){
            free(line);
            return bdd_error(BDD_FORMAT);
      }

      if(line[0] == '@')
      {
         started = true;
         typeR   = true;
            /* The tag ends at a space or at the end of the line. */
         token = strtok(line, " \r\n");
         if(!strcmp(token, "@BDD"))
         {
            type = 1; // TODO add enum/define of types
            continue;
         }
         else
         {
            type = 0; // unknown
            continue;
         }
      }
      if(!started){continue;}
      
      switch(line[0])
      {
         case '#':   // skip comment
            continue;

         case '%':
            token = strtok(line," ");
            if(!strcmp(token, "%Name"))
            {
               nameR = true;

               token = strtok(NULL," ");
               if(token == NULL){
                  free(line);
                  return bdd_error(BDD_FORMAT);
               }

               strncpy(name, token, sizeof(name) - 1);
               name[sizeof(name) - 1] = '\0';
               continue;
            }
            else if(!strcmp(token, "%Vars"))
            {
               varsR = true;

               token = strtok(NULL," ");
               if(token == NULL || (vnum = parseInt(token)) < 0){
                  free(line);
                  return bdd_error(BDD_FORMAT);
               }

               continue;
            }
            else if(!strcmp(token, "%Nodes"))
            {
               nodesR = true;

               token = strtok(NULL," ");
               if(token == NULL || (lh_nodenum = parseInt(token)) < 0){
                  free(line);
                  return bdd_error(BDD_FORMAT);
               }
               continue;
            }
            else if(!strcmp(token, "%Root"))
            {
               rootR = true;

               token = strtok(NULL," ");
               if(!token || (fileroot = parseInt(token)) < 0){
                        free(line);
                        return bdd_error(BDD_FORMAT);
               }

               if(fileroot < 2) // check whether constant
               {
                  orderR = true; // to account for missing ordering
               }
               continue;
            }
            else if(!strcmp(token, "%Ordering"))
            {
               orderR = true;

               if(!varsR){   /* the variable count sizes the ordering */
                  free(line);
                  return bdd_error(BDD_FORMAT);
               }

               for (n=0 ; n<vnum ; n++) 
               {
                  token = strtok(NULL, " ");
                  if(token == NULL || parseInt(token) < 0){
                     free(line);
                     return bdd_error(BDD_FORMAT);
                  }
               }
               continue;
            }
            else
            {  
               free(line);
               return bdd_error(BDD_FORMAT);
            }
            break;
         default:
            break;
      }
   }

   free(line);
   bool allRead = typeR && nameR && rootR && varsR && orderR; // node number is not necessary
   if(!allRead)
   {
      return bdd_error(BDD_FORMAT);
   }


   if (fileroot == 0 || fileroot == 1) // check whether constant
   {
         *root = fileroot;
         return 0;
   }

   if (vnum > bddvarnum  &&  (n=bdd_setvarnum(vnum)) < 0)
      return n;

   if (lh_nodenum < 1)   /* "%Nodes 0" on a non-constant BDD */
      lh_nodenum = 1;
   if ((lh_table=(LoadHash*)malloc(lh_nodenum*sizeof(LoadHash))) == NULL)
      return bdd_error(BDD_MEMORY);

   for (n=0 ; n<lh_nodenum ; n++)
   {
      lh_table[n].first = -1;
      lh_table[n].next = n+1;
      lh_table[n].key = 0;
      lh_table[n].data = 0;   /* so the delref loop below is safe for unused slots */
   }
   lh_table[lh_nodenum-1].next = -1;
   lh_freepos = 0;

   tmproot = bdd_loaddata(ifile);

      /* The table of unresolved nodes is only needed while one file is
         read; the next load starts with a new one of the initial size. */
   free(un_nodes);
   un_nodes = NULL;
   unresolved = 0;
   unresolved_size = LH_INIT_VALUE;

   for (n=0 ; n<lh_nodenum ; n++)
      bdd_delref(lh_table[n].data);

   free(lh_table);
   *root = 0;
   if (tmproot < 0)
      return tmproot;
   else
      *root = tmproot;

   return 0;
}

static int unresolved_realloc()
{
   if(un_nodes == NULL)
   {
      un_nodes = malloc(unresolved_size*sizeof(unresolved_node));
      if(un_nodes == NULL)
         return bdd_error(BDD_MEMORY);
      return 0;
   }

   if(unresolved < unresolved_size*lh_realloc_factor)
   {
      return 0;
   }

   unresolved_size = unresolved_size*2;
   unresolved_node *newTable = (unresolved_node*)realloc(un_nodes, unresolved_size*sizeof(unresolved_node));
   if (newTable == NULL)
      return bdd_error(BDD_MEMORY);
   un_nodes = newTable;
   
   return 0;
}

static void add_unresolved(int key, int var, int high, int low)
{
   unresolved_realloc();
   unresolved_node toadd = {.high = high, .low = low, .key = key, .var = var};
   un_nodes[unresolved] = toadd;
   unresolved++;
   return;
}

static void resolve_nodes(int *root)
{
   for(int i = 0; i<unresolved; i++)
   {
      unresolved_node toresolve = un_nodes[i];
      int lowH  = toresolve.low;
      int highH = toresolve.high;
      if (toresolve.low >= 2)
	      lowH = loadhash_get(toresolve.low);
      if (toresolve.high >= 2)
	      highH = loadhash_get(toresolve.high);

      if ( highH<0 || lowH<0 ){continue;} // check if it is possible to resolve
      else 
      {
         *root = bdd_addref( bdd_ite(bdd_ithvar(toresolve.var), highH, lowH) );

         loadhash_add(toresolve.key, *root);

         if(i == unresolved-1){unresolved--;} // if we processed last element, just decrement the num of unresolved
         else
         {
            un_nodes[i] = un_nodes[unresolved-1]; // else, put last element to the place of processed
            unresolved--;
            i--; // decrement i to include the moved element         
         }

      }
   }
}

static int bdd_loaddata(FILE *ifile)
{
   int key,var,low,high,root=0;
   char *line = NULL;
   size_t lineSize = 0;
   bool warning_printed = false;
   while (getline(&line, &lineSize, ifile) != -1)
   {
      if(line[0] == '#')
      {
         continue;
      }
         /* A node on a variable that does not exist cannot be built,
            neither here nor later as an unresolved node. */
      if (sscanf(line,"%d[%d] %d %d", &key, &var, &low, &high) != 4  ||
          var < 0  ||  var >= bddvarnum)
      {
         free(line);
         return bdd_error(BDD_FORMAT);
      }
   int lowH  = low;
   int highH = high;
      if (low >= 2)
	 lowH = loadhash_get(low);
      if (high >= 2)
	 highH = loadhash_get(high);

      if ( highH<0 || lowH<0 )
      {
         add_unresolved(key, var, high, low);
         if(!warning_printed){
            warning_printed = true;
            fprintf(stderr,"WARNING: Node %d has references to previously undefined nodes. Resolving. Performance will be heavily impacted.\n", key);
         }
      }
      else
      {
         root = bdd_addref( bdd_ite(bdd_ithvar(var), highH, lowH) );

         loadhash_add(key, root);

         resolve_nodes(&root);
      }
   }

   free(line);
   while(unresolved != 0)
   {
      int preunresolved = unresolved;
      resolve_nodes(&root);
      if(preunresolved == unresolved){break;} // detect loop of unresolvable nodes
   }

   if(unresolved != 0){
      fprintf(stderr, "Node with id %d along with other (%d) nodes cannot be resolved.\n",un_nodes[0].key, unresolved-1);
      return bdd_error(BDD_FORMAT);
   }

   return root;
}


/* Links entry slot pos into its bucket. The caller guarantees a free slot. */
static void loadhash_insert(int key, int data)
{
   int hash = key % lh_nodenum;
   int pos = lh_freepos;

   lh_freepos = lh_table[pos].next;
   lh_table[pos].next = lh_table[hash].first;
   lh_table[hash].first = pos;

   lh_table[pos].key = key;
   lh_table[pos].data = data;
   lh_count++;
}


static void loadhash_add(int key, int data)
{
      /* Grow once every entry slot is used. */
   if (lh_freepos == -1  &&  loadhash_realloc() < 0)
      return;
   loadhash_insert(key, data);
}


static int loadhash_get(int key)
{
   int hash = lh_table[key % lh_nodenum].first;

   while (hash != -1  &&  lh_table[hash].key != key)
      hash = lh_table[hash].next;

   if (hash == -1)
      return -1;
   return lh_table[hash].data;
}


/* Doubles the table and rehashes every entry. Used entries are found by
   walking the bucket chains, so slots that were never filled are not read.
   Does not call loadhash_add, which could otherwise grow the table again
   in the middle of the copy. */
static int loadhash_realloc()
{
   int oldSize        = lh_nodenum;
   LoadHash *oldTable = lh_table;
   LoadHash *newTable;

   if ((newTable=(LoadHash*)malloc(2*oldSize*sizeof(LoadHash))) == NULL)
      return bdd_error(BDD_MEMORY);

   lh_table   = newTable;
   lh_nodenum = 2*oldSize;
   for (int n=0 ; n<lh_nodenum ; n++)
   {
      lh_table[n].first = -1;
      lh_table[n].next = n+1;
      lh_table[n].key = 0;
      lh_table[n].data = 0;
   }
   lh_table[lh_nodenum-1].next = -1;
   lh_freepos = 0;
   lh_count = 0;

   for (int b = 0; b < oldSize; b++)
      for (int p = oldTable[b].first; p != -1; p = oldTable[p].next)
         loadhash_insert(oldTable[p].key, oldTable[p].data);

   free(oldTable);
   return 0;
}



/* EOF */