/* matching.h -- Exported procedures from matching.c.  The data	*/
/* structures and global variables are declared in netcmp.h,	*/
/* which must be included first.				*/

#ifdef TCL_NETGEN
#include <tcl.h>
#endif

/* Property matching */

extern int PropertyOptimize(struct objlist *ob, struct nlist *tp, int run,
	int series, int comb);
#ifdef TCL_NETGEN
extern Tcl_Obj *PropertyCheck(struct ElementClass *EC, int do_print,
	int do_list, int *rval);
extern Tcl_Obj *ListMergedDevices(void);
#else
extern void PropertyCheck(struct ElementClass *EC, int do_print,
	int do_list, int *rval);
#endif
extern int TrialPropertyMatch(struct Element *E1, struct Element *E2);
extern void PrintPropertyResults(int do_list);
extern void DumpNetwork(struct objlist *ob, int cidx);
extern void DumpNetworkAll(char *name, int file);

/* Derived properties */

extern void DeriveAreaProperty(struct nlist *tp, int fnum, char *pwidth,
	char *plength);
extern void DerivePerimeterProperty(struct nlist *tp, int fnum, char *pwidth,
	char *plength);

/* Pin matching */

extern int MatchPins(struct nlist *tp1, struct nlist *tp2, int dolist);
