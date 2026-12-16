/* "NETGEN", a netlist-specification tool for VLSI
   Copyright (C) 1989, 1990   Massimo A. Sivilotti
   Author's address: mass@csvax.cs.caltech.edu;
                     Caltech 256-80, Pasadena CA 91125.

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation (any version).

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; see the file copying.  If not, write to
the Free Software Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA. */

/* matching.c -- matching of device properties and cell pins, for netcmp.c */

#include "config.h"

#include <stdio.h>
#include <stdlib.h>  /* for qsort(), abs(), etc */
#include <string.h>
#include <strings.h> /* for strncasecmp() */
#include <math.h>    /* for fabs() */
#include <ctype.h>   /* for toupper() */

#ifdef TCL_NETGEN
#include <tcl.h>
#endif

#include "netgen.h"
#include "netcmp.h"
#include "matching.h"
#include "hash.h"
#include "objlist.h"
#include "netfile.h"
#include "print.h"
#include "dbug.h"
#include "flatten.h"

#ifdef TCL_NETGEN
extern Tcl_Interp *netgeninterp;
#endif

typedef struct _propsort {
    double value;   /* Primary sorting value */
    double avalue;  /* Secondary sorting value */
    double slop;    /* Delta for accepting equality */
    int idx;
    unsigned char flags;
    struct objlist *ob;
} propsort;

/*--------------------------------------------------------------*/
/* Return the relative difference between two property values	*/
/* of type double, as used for comparing them against a		*/
/* tolerance:  The difference divided by the average of the	*/
/* magnitudes, which does not depend on the order of the	*/
/* values. Equal values (including two values of zero) have	*/
/* zero	difference.  A value of zero compared to a non-zero	*/
/* value has a difference of 2 (200%), and two values with	*/
/* opposite signs and the same magnitude have an infinite	*/
/* difference.							*/
/*--------------------------------------------------------------*/

static double PropertyDelta(double a, double b)
{
   if (a == b) return 0.0;
   return 2 * fabs(a - b) / fabs(a + b);
}

/*--------------------------------------------------------------*/
/* Compare two property values for sorting.  NaN values sort	*/
/* after all others.  Tolerance is not considered here, because	*/
/* "within tolerance" is not transitive, and qsort() requires a	*/
/* consistent ordering.						*/
/*--------------------------------------------------------------*/

static int prop_value_cmp(double a, double b)
{
   if (isnan(a)) return isnan(b) ? 0 : 1;
   if (isnan(b)) return -1;
   return (a > b) - (a < b);
}

/*--------------------------------------------------------------*/
/* Property sorting routine used by qsort().  Sorts on "value",	*/
/* and on the original position of the entries if the values	*/
/* are equal.							*/
/*--------------------------------------------------------------*/

static int compare_primary(const void *p1, const void *p2)
{
   propsort *s1, *s2;
   int cmp;

   s1 = (propsort *)p1;
   s2 = (propsort *)p2;

   cmp = prop_value_cmp(s1->value, s2->value);
   return (cmp != 0) ? cmp : s1->idx - s2->idx;
}

/*--------------------------------------------------------------*/
/* Property sorting routine used by qsort().  Sorts on "avalue",	*/
/* and on "value" if the "avalue" of the entries are equal.	*/
/*--------------------------------------------------------------*/

static int compare_secondary(const void *p1, const void *p2)
{
   propsort *s1, *s2;
   int cmp;

   s1 = (propsort *)p1;
   s2 = (propsort *)p2;

   cmp = prop_value_cmp(s1->avalue, s2->avalue);
   return (cmp != 0) ? cmp : compare_primary(p1, p2);
}

/*--------------------------------------------------------------*/
/* Sort a list of properties by primary value ("value"), then	*/
/* by secondary value ("avalue") within each group of entries	*/
/* whose primary values are within tolerance ("slop").  Each	*/
/* entry in a group is compared to the first (smallest) value	*/
/* in the group, so that a chain of near neighbors cannot	*/
/* extend the group beyond the tolerance.  If "relative" is	*/
/* TRUE (for type double), then use the same relative		*/
/* difference as the property check (PropertyCheckMismatch()).	*/
/*--------------------------------------------------------------*/

static void sort_properties(propsort *list, int count, int relative)
{
   int first, end;
   double a, b, slop, diff;

   qsort(list, count, sizeof(propsort), compare_primary);
   for (first = 0; first < count; first = end) {
      a = list[first].value;

      for (end = first + 1; end < count; end++) {
	 b = list[end].value;
	 slop = fmax(list[first].slop, list[end].slop);

	 diff = (relative) ? PropertyDelta(a, b) : fabs(a - b);
	 if (!(diff <= slop)) break;
      }
      if (end - first > 1)
	 qsort(list + first, end - first, sizeof(propsort), compare_secondary);
   }
}

/*--------------------------------------------------------------*/
/* Sort properties of ob1 starting at property idx1 up to	*/
/* property (idx1 + run).  Use series critical property for	*/
/* sorting.  Combine properties by S before sort.  Note that	*/
/* use of "S" implies that the devices are the same in all	*/
/* properties.							*/
/* ob1 is the record before the first property.			*/
/*--------------------------------------------------------------*/

void series_sort(struct objlist *ob1, struct nlist *tp1, int idx1, int run)
{
   struct objlist *obn, *obp;
   propsort *proplist;
   struct property *kl;
   struct valuelist *vl, *sl;
   int i, p, sval, merge_type;
   // double cval, slop;
   int is_float = FALSE;
   int has_crit;
   char ca, co;
   double tval, tslop;
   double aval, pval, oval, aslop, pslop;

   obn = ob1->next;
   for (i = 0; i < idx1; i++) obn = obn->next;

   // Create a structure of length (run) to hold property value
   // and index.  Then sort that list, then use the sorted
   // indexes to sort the actual property linked list.

   proplist = (propsort *)MALLOC(run * sizeof(propsort));

   obp = obn;
   sval = 1;
   pval = aval = oval = 0.0;
   for (i = 0; i < run; i++) {
      has_crit = FALSE;
      merge_type = MERGE_NONE;
      ca = co = (char)0;

      for (p = 0;; p++) {
	 vl = &(obp->instance.props[p]);
	 if (vl->type == PROP_ENDLIST) break;
	 if (vl->key == NULL) continue;
         if ((*matchfunc)(vl->key, "S")) {
	    sval = vl->value.ival;
	    continue;
	 }
         kl = (struct property *)HashLookup(vl->key, &(tp1->propdict));
	 if (kl == NULL) continue;		/* Ignored property */

	 /* Get the property value and slop.  Promote if needed.  Save	*/
	 /* property and slop as type double so they can be sorted.	*/

	 if ((vl->type == PROP_STRING || vl->type == PROP_EXPRESSION) &&
		  	(kl->type != vl->type))
	    PromoteProperty(kl, vl, obp, tp1);
	 if (vl->type == PROP_INTEGER) {
	    tval = (double)vl->value.ival;
	    tslop = (double)kl->slop.ival;
	 }
	 else if (vl->type == PROP_STRING) {
	    /* This is unlikely---no method to merge string properties! */
	    tval = (double)vl->value.string[0]
			+ (double)vl->value.string[1] / 10.0;
	    tslop = (double)0;
	 }
	 else {
	    tval = vl->value.dval;
	    tslop = kl->slop.dval;
	    is_float = TRUE;
	 }

	 if (kl->merge & MERGE_S_CRIT) {
	    has_crit = TRUE;
	    pval = tval;
	    pslop = tslop;
	 }
	 else if (kl->merge & (MERGE_S_ADD | MERGE_S_PAR)) {
	    if ((ca == (char)0) || (toupper(vl->key[0]) > ca)) {
	       merge_type = kl->merge & (MERGE_S_ADD | MERGE_S_PAR);
	       aval = tval;
	       aslop = tslop;
	       ca = toupper(vl->key[0]);
	    }
	 }
	 else if ((co == (char)0) || (toupper(vl->key[0]) > co)) {
	    oval = tval;
	    co = toupper(vl->key[0]);
	 }
      }
      if (has_crit == TRUE) {
	 /* If there is a critical value, then sort first   */
	 /* by critical value				    */
	 proplist[i].value = pval;
	 proplist[i].slop = pslop;

	 /* then sort on additive value times S	*/
	 /* or on non-additive value.		*/
         if (merge_type == MERGE_S_ADD)
	    proplist[i].avalue = aval * (double)sval;
         else if (merge_type == MERGE_S_PAR)
	    proplist[i].avalue = aval / (double)sval;
	 else
	    proplist[i].avalue = (double)sval;
      }
      else {
         if (merge_type != MERGE_NONE) {
	    proplist[i].value = aval;
	    proplist[i].slop = aslop;
	    proplist[i].avalue = (double)sval;
	 }
	 else {
	    proplist[i].value = (double)sval;
	    proplist[i].slop = (double)0;
	    proplist[i].avalue = oval;
	 }
      }
      proplist[i].idx = i;
      proplist[i].ob = obp;
      obp = obp->next;
   }

   obn = obp;	/* Link from last property */

   sort_properties(proplist, run, is_float);

   // Re-sort list
   obp = ob1;
   for (i = 0; i < idx1; i++) obp = obp->next;
   for (i = 0; i < run; i++) {
      obp->next = proplist[i].ob;
      obp = obp->next;
   }
   obp->next = obn;	/* Restore last link */

   FREE(proplist);
}

/*--------------------------------------------------------------*/
/* Sort properties of ob1 starting at property idx1 up to	*/
/* property (idx1 + run).  Use parallel critical property for	*/
/* sorting.  Multiply critical property by M before sort.	*/
/* ob1 is the record before the first property.			*/
/*--------------------------------------------------------------*/

void parallel_sort(struct objlist *ob1, struct nlist *tp1, int idx1, int run)
{
   struct objlist *obn, *obp;
   propsort *proplist;
   struct property *kl;
   struct valuelist *vl;
   int is_float = FALSE;
   int i, p, mval, merge_type;
   int has_crit;
   char ca, co;
   double tval, tslop;
   double aval, pval, oval, aslop, pslop;

   obn = ob1->next;
   for (i = 0; i < idx1; i++) obn = obn->next;

   /* Create a structure of length (run) to hold critical property
    * value and index.  Then sort that list, then use the sorted
    * indexes to sort the actual property linked list.
    *
    * Collect properties of interest that we can potentially sort on.
    * That includes the M value, critical parameter, additive value(s),
    * and finally any parameter.  Keep these values and their slop.
    * If there is a critical value, then sort on additive values * M.
    * If not, then sort on M and additive values.
    */

   proplist = (propsort *)MALLOC(run * sizeof(propsort));

   obp = obn;
   pval = aval = oval = 0.0;
   for (i = 0; i < run; i++) {
      mval = 1;
      has_crit = FALSE;
      merge_type = MERGE_NONE;
      ca = co = (char)0;

      for (p = 0;; p++) {
	 vl = &(obp->instance.props[p]);
	 if (vl->type == PROP_ENDLIST) break;
	 if (vl->key == NULL) continue;
         if ((*matchfunc)(vl->key, "M")) {
	    mval = vl->value.ival;
	    continue;
	 }
         kl = (struct property *)HashLookup(vl->key, &(tp1->propdict));
	 if (kl == NULL) continue;		/* Ignored property */

	 /* Get the property value and slop.  Promote if needed.  Save	*/
	 /* property and slop as type double so they can be sorted.	*/

	 if ((vl->type == PROP_STRING || vl->type == PROP_EXPRESSION) &&
		  	(kl->type != vl->type))
	    PromoteProperty(kl, vl, obp, tp1);
	 if (vl->type == PROP_INTEGER) {
	    tval = (double)vl->value.ival;
	    tslop = (double)kl->slop.ival;
	 }
	 else if (vl->type == PROP_STRING) {
	    /* This is unlikely---no method to merge string properties! */
	    tval = (double)vl->value.string[0]
			+ (double)vl->value.string[1] / 10.0;
	    tslop = (double)0;
	 }
	 else {
	    tval = vl->value.dval;
	    tslop = kl->slop.dval;
	    is_float = TRUE;
	 }

	 if (kl->merge & MERGE_P_CRIT) {
	    has_crit = TRUE;
	    pval = tval;
	    pslop = tslop;
	 }
	 else if (kl->merge & (MERGE_P_ADD | MERGE_P_PAR)) {
	    if ((ca == (char)0) || (toupper(vl->key[0]) > ca)) {
	       merge_type = kl->merge & (MERGE_P_ADD | MERGE_P_PAR);
	       aval = tval;
	       aslop = tslop;
	       ca = toupper(vl->key[0]);
	    }
	 }
	 else if ((co == (char)0) || (toupper(vl->key[0]) > co)) {
	    oval = tval;
	    co = toupper(vl->key[0]);
	 }
      }
      if (has_crit == TRUE) {
	 /* If there is a critical value, then sort first   */
	 /* by critical value				    */
	 proplist[i].value = pval;
	 proplist[i].slop = pslop;

	 /* then sort on additive value times M	*/
	 /* or on non-additive value.		*/
         if (merge_type == MERGE_P_ADD)
	    proplist[i].avalue = aval * (double)mval;
         else if (merge_type == MERGE_P_PAR)
	    proplist[i].avalue = aval / (double)mval;
	 else
	    proplist[i].avalue = (double)mval;
      }
      else {
         if (merge_type != MERGE_NONE) {
	    proplist[i].value = aval;
	    proplist[i].slop = aslop;
	    proplist[i].avalue = (double)mval;
	 }
	 else {
	    proplist[i].value = (double)mval;
	    proplist[i].slop = (double)0;
	    proplist[i].avalue = oval;
	 }
      }
      proplist[i].idx = i;
      proplist[i].ob = obp;
      obp = obp->next;
   }

   obn = obp;	/* Link from last property */

   sort_properties(proplist, run, is_float);

   // Re-sort list
   obp = ob1;
   for (i = 0; i < idx1; i++) obp = obp->next;
   for (i = 0; i < run; i++) {
      obp->next = proplist[i].ob;
      obp = obp->next;
   }
   obp->next = obn;	/* Restore last link */

   FREE(proplist);
}

/*--------------------------------------------------------------*/
/* "ob" points to the first property record of an object	*/
/* instance.  Check if there are multiple property records.  If	*/
/* so, group them by same properties of interest, order them by	*/
/* critical property (if defined), and merge devices with the	*/
/* same properties (by summing property "M" for devices)	*/
/*								*/
/* For final optimization, if comb == 1 and M > 1, then merge	*/
/* the critical property over M and set M to 1.			*/
/*								*/
/* Return the number of devices modified.			*/
/*--------------------------------------------------------------*/

typedef struct _proplink *proplinkptr;
typedef struct _proplink {
   struct property *prop;
   proplinkptr next;
} proplink;

/* Used by PropertyOptimize() to join the instance names of property	*/
/* records that are combined.  The names are linked by index and copied	*/
/* only once, as there can be a large number of records.		*/

struct record_link {
   struct objlist *rec;		/* Property record */
   int head;			/* 1st record in list of names, or -1 */
   int last;			/* Last record in list of names */
   int next;			/* Next record in the same list, or -1 */
};

/* Move the names from record "from" to record "to" */

static void link_names(struct record_link *rlink, int to, int from)
{
   if (rlink[from].head < 0) return;
   if (rlink[to].head < 0)
      rlink[to].head = rlink[from].head;
   else
      rlink[rlink[to].last].next = rlink[from].head;
   rlink[to].last = rlink[from].last;
   rlink[from].head = -1;
}

/* Copy all linked names into the records that now stand for them */

static void join_names(struct record_link *rlink, int run)
{
   int i, j, len;
   char *newname, *dptr;

   for (i = 0; i < run; i++) {
      j = rlink[i].head;
      if ((j < 0) || (rlink[j].next < 0)) continue;

      len = 0;
      for (; j >= 0; j = rlink[j].next)
	 if (IsRecordNamed(rlink[j].rec)) len += strlen(rlink[j].rec->name) + 1;
      if (len == 0) continue;

      newname = dptr = (char *)MALLOC(len);
      for (j = rlink[i].head; j >= 0; j = rlink[j].next) {
	 if (!IsRecordNamed(rlink[j].rec)) continue;
	 if (dptr != newname) *dptr++ = PROP_NAME_SEP;
	 strcpy(dptr, rlink[j].rec->name);
	 dptr += strlen(dptr);
      }
      FreeString(rlink[i].rec->name);
      rlink[i].rec->name = newname;
   }
}

int PropertyOptimize(struct objlist *ob, struct nlist *tp, int run, int series,
	int comb)
{
   struct record_link *rlink;
   struct objlist *ob2, *obt;
   struct property *kl, *m_rec, **plist;
   unsigned char **clist;
   struct valuelist ***vlist, *vl, *vl2, *newvlist, critval;
   proplinkptr plink, ptop;
   int pcount, p, i, j, k, pmatch, ival, ctype;
   double dval;
   static struct valuelist nullvl, dfltvl;
   char multiple[2], other[2];
   int changed = 0, fail = 0;

   multiple[1] = '\0';
   multiple[0] = (series == TRUE) ? 'S' : 'M';
   other[1] = '\0';
   other[0] = (series == TRUE) ? 'M' : 'S';

   nullvl.type = PROP_INTEGER;
   nullvl.value.ival = 0;

   if (run == 0) return 0;	// Sanity check.

   // Look through master cell property list and create
   // an array of properties of interest to fill in order.

   m_rec = NULL;
   ptop = NULL;
   pcount = 1;
   kl = (struct property *)HashFirst(&(tp->propdict));
   while (kl != NULL) {
      // Make a linked list so we don't have to iterate through the hash again 
      plink = (proplinkptr)MALLOC(sizeof(proplink));
      plink->prop = kl;
      plink->next = ptop;
      ptop = plink;
      if ((*matchfunc)(kl->key, multiple)) {
	 kl->idx = 0;
	 m_rec = kl;
      }
      else
	 kl->idx = pcount++;

      kl = (struct property *)HashNext(&(tp->propdict));
   }
   // Recast the linked list as an array
   plist = (struct property **)CALLOC(pcount, sizeof(struct property *));
   vlist = (struct valuelist ***)CALLOC(pcount, sizeof(struct valuelist **));
   clist = (unsigned char **)CALLOC(pcount, sizeof(unsigned char *));
   if (m_rec == NULL) {
      vlist[0] = (struct valuelist **)CALLOC(run, sizeof(struct valuelist *));
      clist[0] = (unsigned char *)CALLOC(run, sizeof(unsigned char));
   }

   while (ptop != NULL) {
      plist[ptop->prop->idx] = ptop->prop;
      vlist[ptop->prop->idx] = (struct valuelist **)CALLOC(run,
		sizeof(struct valuelist *));
      clist[ptop->prop->idx] = (unsigned char *)CALLOC(run, sizeof(unsigned char));
      plink = ptop->next;
      FREE(ptop);
      ptop = plink;
   }
   
   // Now, for each property record, sort the properties of interest
   // so that they are all in order.  Property "M" ("S") goes in position
   // zero.

   i = 0;
   for (ob2 = ob; ob2 && ob2->type == PROPERTY; ob2 = ob2->next) {
      for (p = 0;; p++) {
	 vl = &(ob2->instance.props[p]);
	 if (vl->type == PROP_ENDLIST) break;
	 if (vl->key == NULL) continue;
	 kl = (struct property *)HashLookup(vl->key, &(tp->propdict));
	 if (kl == NULL && m_rec == NULL) {
	    if ((*matchfunc)(vl->key, multiple)) {
	       vlist[0][i] = vl;
	    }
	 }
	 if (kl == NULL) {
	    /* Setting both M > 1 and S > 1 is topologically	*/
	    /* ambiguous.  If global option ExactTopology is	*/
	    /* enabled, then this will cause a failure.  	*/
	    /* Otherwise, it is allowed.			*/

	    if (ExactTopology) {
		if ((*matchfunc)(vl->key, other)) {
		    if (vl->type == PROP_INTEGER)
			if (vl->value.ival > 1)
			    fail = 1;
		}
	    }
	 }
 	 else if (kl != NULL) {
	    vlist[kl->idx][i] = vl;
	    if (series == FALSE) {
		if (kl->merge & (MERGE_P_ADD | MERGE_P_PAR | MERGE_P_CRIT))
		    clist[kl->idx][i] = kl->merge &
			    (MERGE_P_ADD | MERGE_P_PAR | MERGE_P_CRIT);
	    }
	    else if (series == TRUE) {
		if (kl->merge & (MERGE_S_ADD | MERGE_S_PAR | MERGE_S_CRIT))
		    clist[kl->idx][i] = kl->merge &
			    (MERGE_S_ADD | MERGE_S_PAR | MERGE_S_CRIT);
	    }
	 }
      }
      if (++i == run) break;
   }

   // Check for "M" ("S") records with type double and promote them to integer
   for (i = 0; i < run; i++) {
      vl = vlist[0][i];
      if (vl != NULL) {
         if (vl->type == PROP_DOUBLE) {
            vl->type = PROP_INTEGER;
	    vl->value.ival = (int)(vl->value.dval + 0.5);
         }
      }
   }

   // Keep track of the names of devices in records that are combined.
   rlink = (struct record_link *)CALLOC(run, sizeof(struct record_link));
   for (i = 0, ob2 = ob; i < run; i++, ob2 = ob2->next) {
      rlink[i].rec = ob2;
      rlink[i].head = rlink[i].last = i;
      rlink[i].next = -1;
   }

   // Now combine records with same properties by summing M (S).
   if (comb == FALSE) {
      for (i = 0; i < run - 1; i++) {
	 int nr_empty = 0;

	 // Ignore a record that was already combined with another one.
	 // Other records may be within tolerance of it but not of the
	 // record that it was combined with.
	 if ((i > 0) && (vlist[0][i] != NULL) && (vlist[0][i]->value.ival == 0))
	    continue;

	 for (j = i + 1; j < run; j++) {
	    pmatch = 0;
	    for (p = 1; p < pcount; p++) {
	       kl = plist[p];
	       vl = vlist[p][i];
	       vl2 = vlist[p][j];
	       if (vl == NULL && vl2 == NULL) {
		  pmatch++;
		  continue;
	       }

	       // If either value is missing, it takes kl->pdefault
	       // and must apply promotions if necessary.

	       else if (vl == NULL || vl2 == NULL) {
		  if (vl == NULL) {
		     if (kl->type != vlist[p][j]->type)
			PromoteProperty(kl, vl2, ob2, tp);
		     vl = &dfltvl;
		  }
		  else {
		     if (kl->type != vlist[p][i]->type)
			PromoteProperty(kl, vl, ob2, tp);
		     vl2 = &dfltvl;
		  }
		  dfltvl.type = kl->type;
		  switch (kl->type) {
		     case PROP_STRING:
			dfltvl.value.string = kl->pdefault.string;
			break;
		     case PROP_INTEGER:
			dfltvl.value.ival = kl->pdefault.ival;
			break;
		     case PROP_DOUBLE:
		     case PROP_VALUE:
			dfltvl.value.ival = kl->pdefault.ival;
			break;
		     case PROP_EXPRESSION:
			dfltvl.value.stack = kl->pdefault.stack;
			break;
		  }
	       }

	       switch(vl->type) {
		  case PROP_DOUBLE:
		  case PROP_VALUE:
	       	     if ((vl2->type == PROP_DOUBLE) || (vl2->type == PROP_VALUE)) {
			dval = PropertyDelta(vl->value.dval, vl2->value.dval);
			if (dval <= kl->slop.dval) pmatch++;
		     }
		     break;
		  case PROP_INTEGER:
		     if (vl2->type == PROP_INTEGER) {
			ival = abs(vl->value.ival - vl2->value.ival);
			if (ival <= kl->slop.ival) pmatch++; 
		     }
		     break;
		  case PROP_STRING:
		     if (vl2->type == PROP_STRING) {
			if ((*matchfunc)(vl->value.string, vl2->value.string)) pmatch++;
		     }
		     break;

		  /* Will not attempt to match expressions, but it could
		   * be done with some minor effort by matching each
		   * stack token and comparing those that are strings.
		   * Likewise, will not attempt to match properties
		   * whose types are mismatched, but they could be
		   * promoted here.
		   */
	       }
	    }
	    if (fail == 1) {
	       /* If failure due to need to prevent M > 1 and S > 1 on 	*/
	       /* the same device, then do not do optimization.  If	*/
	       /* optimization could have been done, return -1.		*/

	       if (pmatch == (pcount - 1))
		  changed = -1;
	    }
	    else if (pmatch == (pcount - 1)) {
	       // Sum M (S) (p == 0) records and remove one record
	       if (vlist[0][i] == NULL) {
		  // Add this to the end of the property record
		  // find ith record in ob
		  p = 0;
		  for (ob2 = ob; p != i; ob2 = ob2->next, p++);
		  /* Sanity check */
		  if (ob2->type != PROPERTY) {
    		     Fprintf(stderr, "Incorrect property run count!\n");
		     continue;
		  }
		  // Count entries, add one, reallocate
		  for (p = 0;; p++) {
		     vl = &ob2->instance.props[p];
		     if (vl->type == PROP_ENDLIST) break;
		  }
		  p++;
		  newvlist = (struct valuelist *)CALLOC(p + 1,
				sizeof(struct valuelist));
		  // Move end record forward
	  	  vl = &newvlist[p];
	  	  vl->key = NULL;
	  	  vl->type = PROP_ENDLIST;
	  	  vl->value.ival = 0;

	  	  // Add "M" ("S") record behind it
	  	  vl = &newvlist[--p];
	  	  vl->key = strsave(multiple);
	  	  vl->type = PROP_INTEGER;
	  	  vl->value.ival = 1;
	  	  vlist[0][i] = vl;
	  	  // Copy the rest of the records and regenerate vlist
	  	  for (--p; p >= 0; p--) {
		     vl = &newvlist[p];
		     vl->key = ob2->instance.props[p].key;
		     vl->type = ob2->instance.props[p].type;
		     vl->value = ob2->instance.props[p].value;

		     kl = (struct property *)HashLookup(vl->key, &(tp->propdict));
		     if (kl != NULL) vlist[kl->idx][i] = vl;
		  }

		  // Replace instance properties with the new list
		  FREE(ob2->instance.props);
		  ob2->instance.props = newvlist;
	       }

	       if (vlist[0][j] == NULL) {
		  vlist[0][j] = &nullvl;	// Mark this position
		  vlist[0][i]->value.ival++;
		  link_names(rlink, i, j);
	       }
	       else if (vlist[0][j]->value.ival > 0) {
		  vlist[0][i]->value.ival += vlist[0][j]->value.ival;
		  vlist[0][j]->value.ival = 0;
		  link_names(rlink, i, j);
	       }
	       else
		  nr_empty++;
	    }
	 }
	 // If everything from i to the end of the run has been matched
	 // and zeroed out, then nothing more can be merged.
	 if (nr_empty == (run - (i + 1)))
	    break;
      }
   }

   // If comb == TRUE, reduce M (or S) to 1 by merging additive properties
   // (if any)

   if (comb == TRUE) {
      double pd;
      int hascrit = FALSE;
      int mult, cidx = -1;
      struct valuelist **avl, **cvl;
      struct valuelist *cvlp;

      critval.type = PROP_ENDLIST;
      critval.value.dval = 0.0;

      /* Track properties separately so that multiple properties can be
       * added together (e.g., area and perimeter)
       */
      avl = (struct valuelist **)CALLOC(pcount, sizeof(struct valuelist *));
      cvl = (struct valuelist **)CALLOC(pcount, sizeof(struct valuelist *));

      for (i = 0; i < run; i++) {
	 for (p = 0; p < pcount; p++) avl[p] = NULL;

	 if (vlist[0][i] == NULL)
	    mult = 1;
	 else
	    mult = vlist[0][i]->value.ival;
	 changed = 0;

	 /* For all properties that are not M, S, or crit,		*/
	 /* combine as specified by the merge type of the property.	*/

	 for (p = 1; p < pcount; p++) {
	    kl = plist[p];
	    vl = vlist[p][i];
	    ctype = clist[p][i];

	    /* critical properties never combine, but track them */
	    if ((series == TRUE) && (ctype & MERGE_S_CRIT)) {
		hascrit = TRUE;
	        pd = PropertyDelta(vl->value.dval, critval.value.dval);
		if ((vl->type != critval.type) || (pd > kl->slop.dval))
		{
		    critval.type = vl->type;
		    critval.value = vl->value;
		    cidx = i;
		}
		continue;
	    }
	    if ((series == FALSE) && (ctype & MERGE_P_CRIT)) {
		hascrit = TRUE;
	        pd = PropertyDelta(vl->value.dval, critval.value.dval);
		if ((vl->type != critval.type) || (pd > kl->slop.dval))
		{
		    critval.type = vl->type;
		    critval.value = vl->value;
		    cidx = i;
		}
		continue;
	    }

	    if (mult > 1) {
		if (ctype & (MERGE_S_ADD | MERGE_P_ADD)) {
		    if (vl->type == PROP_INTEGER)
			vl->value.ival *= mult;
		    else if (vl->type == PROP_DOUBLE)
			vl->value.dval *= (double)mult;
		    vlist[0][i]->value.ival = 1;
		    changed += mult;
		}
		else if (ctype & (MERGE_S_PAR | MERGE_P_PAR)) {
		    /* Technically one should check if divide-by-mult */	
		    /* reduces the value to < 1 and promote to double */
		    /* if so, but that's a very unlikely case.	*/
		    if (vl->type == PROP_INTEGER)
			vl->value.ival /= mult;
		    else if (vl->type == PROP_DOUBLE)
			vl->value.dval /= (double)mult;
		    vlist[0][i]->value.ival = 1;
		    changed += mult;
		}
	    }
	    if (ctype & (MERGE_S_ADD | MERGE_P_ADD | MERGE_S_PAR | MERGE_P_PAR))
		avl[p] = vl;
         }
	 if (hascrit == FALSE) cidx = 0;	/* No critical property */

	 /* Each time a new critical value is found, set the location	*/
	 /* of the property record that will collect the summation or	*/
	 /* parallel combination of values.				*/
	 if (cidx == i) {
	    for (p = 1; p < pcount; p++) {
	 	cvl[p] = avl[p];
	    }
	 }

	 /* Sorting should have put all records with the same critical	*/
	 /* value together sequentially.  So if there are still		*/
	 /* multiple property records, then merge them into the first	*/
	 /* record with the same critical property value.  If no 	*/
	 /* critical value exists, then all records can be merged.	*/

	 if ((i > 0) && (cidx >= 0) && (cidx < i)) {
	    for (p = 1; p < pcount; p++) {
		vl = vlist[p][i];
		ctype = clist[p][i];
		cvlp = cvl[p];

		if (ctype & (MERGE_S_ADD | MERGE_P_ADD | MERGE_S_PAR | MERGE_P_PAR))
		    link_names(rlink, cidx, i);

		if (ctype & (MERGE_S_ADD | MERGE_P_ADD)) {
		    if (!vlist[0][i]) {
			/* Create an entry with M = 0 to force removal */
			vlist[0][i] = (struct valuelist *)CALLOC(1,
				sizeof(struct valuelist));
		    }
		    vlist[0][i]->value.ival = 0;	/* set M to 0 */
		    if (cvlp && (cvlp->type == PROP_INTEGER))
		    {
			if (vl->type == PROP_INTEGER)
			    cvlp->value.ival += vl->value.ival;
			else {
			    cvlp->type = PROP_DOUBLE;
			    cvlp->value.dval = (double)cvlp->value.ival + vl->value.dval;
			}
		    }
		    else if ((cvlp && vl->type == PROP_DOUBLE))
		    {
			if (vl->type == PROP_INTEGER)
			    cvlp->value.dval += (double)vl->value.ival;
			else
			    cvlp->value.dval += vl->value.dval;
		    }
		}
		else if (ctype & (MERGE_S_PAR | MERGE_P_PAR)) {
		    if (!vlist[0][i]) {
			/* Create an entry with M = 0 to force removal */
			vlist[0][i] = (struct valuelist *)CALLOC(1,
				sizeof(struct valuelist));
		    }
		    vlist[0][i]->value.ival = 0;    /* set M to 0 */
		    /* Parallel value combination: (X * Y) / (X + Y)
		     * To do parallel combination, both types need to
		     * be double, so recast them if they are integer.
		     */
		    if (vl->type == PROP_INTEGER) {
			vl->type = PROP_DOUBLE;
			vl->value.dval = (double)(vl->value.ival);
		    }
		    if (cvlp && (cvlp->type == PROP_INTEGER)) {
			cvlp->type = PROP_DOUBLE;
			cvlp->value.dval = (double)cvlp->value.ival;
		    }
		    if ((cvlp && (vl->type == PROP_DOUBLE))) {
			cvlp->value.dval =
				(vl->value.dval * cvlp->value.dval) /
				(vl->value.dval + cvlp->value.dval);
		    }
		}
	    }
	 }
  	 if ((Debug == TRUE) && (changed > 0)) {
	    if (series)
		Printf("Combined %d series devices.\n", changed);
	    else
		Printf("Combined %d parallel devices.\n", changed);
	 }
      }

      FREE(avl);
      FREE(cvl);
   }

   join_names(rlink, run);
   FREE(rlink);

   // Remove entries with M (S) = 0
   ob2 = ob;
   for (i = 1; i < run; i++) {
      vl = vlist[0][i];
      if (vl != NULL && vl->value.ival == 0) {
	 obt = ob2->next;
	 ob2->next = ob2->next->next;
	 FreeObjectAndHash(obt, tp);
         changed++;
      }
      else
	 ob2 = ob2->next;
   }

cleanup:

   // Cleanup memory allocation
   for (p = 0; p < pcount; p++) {
      kl = (struct property *)plist[p];
      if (kl) kl->idx = 0;
      FREE(vlist[p]);
      FREE(clist[p]);
   }
   FREE(plist);
   FREE(vlist);
   FREE(clist);

   return changed;
}

#ifdef TCL_NETGEN

/*--------------------------------------------------------------*/
/* Generate a Tcl list entry for a property mismatching pair	*/
/*--------------------------------------------------------------*/

Tcl_Obj *PropertyList(struct valuelist *vl1, struct valuelist *vl2)
{
   Tcl_Obj *mobj, *mpair, *propobj;

   mpair = Tcl_NewListObj(0, NULL);

   mobj = Tcl_NewListObj(0, NULL);
   if (vl1 == NULL)
      propobj = Tcl_NewStringObj("(no matching parameter)", -1);
   else
      propobj = Tcl_NewStringObj(vl1->key, -1);
   Tcl_ListObjAppendElement(netgeninterp, mobj, propobj);

   if (vl1 == NULL)
      propobj = Tcl_NewStringObj("(no value)", -1);
   else if (vl1->type == PROP_INTEGER)
      propobj = Tcl_NewIntObj(vl1->value.ival);
   else if (vl1->type == PROP_DOUBLE)
      propobj = Tcl_NewDoubleObj(vl1->value.dval);
   else if (vl1->type == PROP_STRING)
      propobj = Tcl_NewStringObj(vl1->value.string, -1);
   Tcl_ListObjAppendElement(netgeninterp, mobj, propobj);

   Tcl_ListObjAppendElement(netgeninterp, mpair, mobj);

   mobj = Tcl_NewListObj(0, NULL);
   if (vl2 == NULL)
      propobj = Tcl_NewStringObj("(no matching parameter)", -1);
   else
      propobj = Tcl_NewStringObj(vl2->key, -1);
   Tcl_ListObjAppendElement(netgeninterp, mobj, propobj);

   if (vl2 == NULL)
      propobj = Tcl_NewStringObj("(no value)", -1);
   else if (vl2->type == PROP_INTEGER)
      propobj = Tcl_NewIntObj(vl2->value.ival);
   else if (vl2->type == PROP_DOUBLE)
      propobj = Tcl_NewDoubleObj(vl2->value.dval);
   else if (vl2->type == PROP_STRING)
      propobj = Tcl_NewStringObj(vl2->value.string, -1);
   else if (vl2->type == PROP_EXPRESSION)
      propobj = Tcl_NewStringObj("(unresolved expression)", -1);
   Tcl_ListObjAppendElement(netgeninterp, mobj, propobj);

   Tcl_ListObjAppendElement(netgeninterp, mpair, mobj);
   return mpair;
}
#endif

/*--------------------------------------------------------------*/
/* Compare two strings for qsort(), comparing numbers within	*/
/* them by value (e.g., "M2" is before "M10").			*/
/*--------------------------------------------------------------*/

static int name_cmp(const void *a, const void *b)
{
   const char *s1 = *(char * const *)a;
   const char *s2 = *(char * const *)b;
   int len1, len2, result;

   while (*s1 && *s2) {
      if (isdigit((unsigned char)*s1) && isdigit((unsigned char)*s2)) {
	 while (*s1 == '0') s1++;
	 while (*s2 == '0') s2++;
	 for (len1 = 0; isdigit((unsigned char)s1[len1]); len1++);
	 for (len2 = 0; isdigit((unsigned char)s2[len2]); len2++);
	 if (len1 != len2) return len1 - len2;
	 if ((result = strncmp(s1, s2, len1)) != 0) return result;
	 s1 += len1;
	 s2 += len2;
      }
      else {
	 if (*s1 != *s2) break;
	 s1++;
	 s2++;
      }
   }
   return (int)(unsigned char)*s1 - (int)(unsigned char)*s2;
}

/*--------------------------------------------------------------*/
/* Return a sorted array of the names of the devices that	*/
/* property record "ob" stands for, and the number of names in	*/
/* "count".  Return NULL if the record has no names (because	*/
/* the device was not merged).  Use free_names() to free it.	*/
/*--------------------------------------------------------------*/

static char **get_names(struct objlist *ob, int *count)
{
   char **names, *sptr, *eptr;
   int i, n;

   n = ((ob == NULL) || (ob->type != PROPERTY)) ? 0 : CountRecordNames(ob);
   *count = n;
   if (n == 0) return NULL;

   /* The last entry is the string that the others point into */
   names = (char **)MALLOC((n + 1) * sizeof(char *));
   names[n] = sptr = strsave(ob->name);
   for (i = 0; i < n; i++) {
      /* Remove leading slash, if any */
      names[i] = (*sptr == '/') ? sptr + 1 : sptr;
      if ((eptr = strchr(sptr, PROP_NAME_SEP)) != NULL) {
	 *eptr = '\0';
	 sptr = eptr + 1;
      }
   }
   qsort(names, n, sizeof(char *), name_cmp);
   return names;
}

static void free_names(char **names, int count)
{
   if (names == NULL) return;
   FreeString(names[count]);
   FREE(names);
}

/*--------------------------------------------------------------*/
/* Return the index in "names" of the name to print for a	*/
/* property record.  This is the name of the instance that the	*/
/* devices were merged into ("inst") if it is one of them.	*/
/*--------------------------------------------------------------*/

static int main_name(char **names, int count, char *inst)
{
   int i;

   for (i = 0; i < count; i++)
      if (!strcmp(names[i], inst)) return i;
   return 0;
}

/*--------------------------------------------------------------*/
/* Return a copy of the name to print for property record "ob"	*/
/* of instance "inst".						*/
/*--------------------------------------------------------------*/

static char *record_name(struct objlist *ob, char *inst)
{
   char **names, *result;
   int count;

   names = get_names(ob, &count);
   result = strsave((names) ? names[main_name(names, count, inst)] : inst);
   free_names(names, count);
   return result;
}

/*--------------------------------------------------------------*/
/* If property record "ob" of instance "inst" stands for more	*/
/* than one device, then print the names of the devices.  Print	*/
/* only the first few if there are many.			*/
/*--------------------------------------------------------------*/

#define MAX_MERGED_NAMES 8

static void print_merged(int cidx, struct objlist *ob, char *inst)
{
   char **names, *cptr;
   int i, count, plen;

   names = get_names(ob, &count);
   if (count > 1) {
      /* Print the device model name (up to the last colon) only once */
      cptr = strrchr(names[0], ':');
      plen = (cptr == NULL) ? 0 : (int)(cptr - names[0]) + 1;
      for (i = 1; i < count; i++)
	 if (strncmp(names[i], names[0], plen)) plen = 0;

      Fprintf(stdout, " circuit%d %s is %d merged devices: ", cidx,
		names[main_name(names, count, inst)], count);
      for (i = 0; (i < count) && (i < MAX_MERGED_NAMES); i++)
	 Fprintf(stdout, "%s%s", (i == 0) ? "" : ", ", names[i] + plen);
      if (count > MAX_MERGED_NAMES)
	 Fprintf(stdout, ", and %d more", count - MAX_MERGED_NAMES);
      Fprintf(stdout, "\n");
   }
   free_names(names, count);
}

/*--------------------------------------------------------------*/
/* Print the names of the devices being compared, ahead of the	*/
/* list of mismatched properties.  If "first" is FALSE, then	*/
/* the names of any merged devices have already been printed.	*/
/*--------------------------------------------------------------*/

static void print_instances(struct objlist *ob1, char *inst1,
	struct objlist *ob2, char *inst2, int first)
{
   char *name1, *name2;

   name1 = record_name(ob1, inst1);
   name2 = record_name(ob2, inst2);
   Fprintf(stdout, "%s vs. %s:\n", name1, name2);
   FreeString(name1);
   FreeString(name2);

   if (first) {
      print_merged(1, ob1, inst1);
      print_merged(2, ob2, inst2);
   }
}

#ifdef TCL_NETGEN

/*--------------------------------------------------------------*/
/* Property list starts with a pair of instance names, followed	*/
/* by a list of corresponding but mismatched properties.  The	*/
/* names are those of the devices that property records "ob1"	*/
/* and "ob2" came from (see record_name()).			*/
/*--------------------------------------------------------------*/

Tcl_Obj *NewPropertyList(struct objlist *ob1, char *inst1,
	struct objlist *ob2, char *inst2)
{
   Tcl_Obj *proplist;
   Tcl_Obj *mpair, *instobj;
   char *name;

   mpair = Tcl_NewListObj(0, NULL);
   name = record_name(ob1, inst1);
   instobj = Tcl_NewStringObj(name, -1);
   Tcl_ListObjAppendElement(netgeninterp, mpair, instobj);
   FreeString(name);
   name = record_name(ob2, inst2);
   instobj = Tcl_NewStringObj(name, -1);
   Tcl_ListObjAppendElement(netgeninterp, mpair, instobj);
   FreeString(name);

   proplist = Tcl_NewListObj(0, NULL);
   Tcl_ListObjAppendElement(netgeninterp, proplist, mpair);
   return proplist;
}

/*--------------------------------------------------------------*/
/* Return a Tcl list of the merged devices in a circuit.  Each	*/
/* entry is the name of the instance that the devices were	*/
/* merged into, and a list with one entry per property record,	*/
/* which is the list of names of devices that the record stands	*/
/* for (more than one if their properties were combined).	*/
/*--------------------------------------------------------------*/

static Tcl_Obj *MergedDeviceList(struct nlist *tc)
{
   struct objlist *ob, *pob;
   Tcl_Obj *clist, *dlist, *rlist, *nlist;
   char **names, *inst;
   int i, count;

   clist = Tcl_NewListObj(0, NULL);
   for (ob = (tc == NULL) ? NULL : tc->cell; ob != NULL; ob = ob->next) {
      if ((ob->type != FIRSTPIN) || (CountMergedDevices(ob) == 0)) continue;

      rlist = Tcl_NewListObj(0, NULL);
      for (pob = ob->next; pob && (pob->type > FIRSTPIN); pob = pob->next);
      for (; pob && (pob->type == PROPERTY); pob = pob->next) {
	 if ((names = get_names(pob, &count)) == NULL) continue;
	 nlist = Tcl_NewListObj(0, NULL);
	 for (i = 0; i < count; i++)
	    Tcl_ListObjAppendElement(netgeninterp, nlist,
			Tcl_NewStringObj(names[i], -1));
	 Tcl_ListObjAppendElement(netgeninterp, rlist, nlist);
	 free_names(names, count);
      }
      inst = ob->instance.name;
      if (*inst == '/') inst++;		// Remove leading slash, if any
      dlist = Tcl_NewListObj(0, NULL);
      Tcl_ListObjAppendElement(netgeninterp, dlist, Tcl_NewStringObj(inst, -1));
      Tcl_ListObjAppendElement(netgeninterp, dlist, rlist);
      Tcl_ListObjAppendElement(netgeninterp, clist, dlist);
   }
   return clist;
}

/* Return the list of merged devices in both circuits being compared */

Tcl_Obj *ListMergedDevices(void)
{
   Tcl_Obj *mlist;

   mlist = Tcl_NewListObj(0, NULL);
   Tcl_ListObjAppendElement(netgeninterp, mlist, MergedDeviceList(Circuit1));
   Tcl_ListObjAppendElement(netgeninterp, mlist, MergedDeviceList(Circuit2));
   return mlist;
}

#endif

/*--------------------------------------------------------------*/
/* The core of PropertyMatch(), check if a single property	*/
/* record matches between instance tp1 and tp2.  If do_print	*/
/* is 1, then print the mismatch results.			*/
/*								*/
/* If rval != NULL, then return the count of mismatches		*/
/* and return -1 in *rval if there is a mismatch in the		*/
/* number of property records following the one checked.  If	*/
/* rval == NULL, then return 1 if there is a mismatch in M or	*/
/* 2 if there is a mismatch in S; otherwise return 0, meaning	*/
/* that no final optimization is possible.			*/
/*--------------------------------------------------------------*/

#ifdef TCL_NETGEN
Tcl_Obj *
#else
void
#endif
PropertyCheckMismatch(struct objlist *tp1, struct nlist *tc1,
	char *inst1, struct objlist *tp2, struct nlist *tc2,
	char *inst2, struct Element *E1, struct Element *E2,
	int do_print, int do_list, int *count, int *rval)
{
   int mismatches = 0;
   int len2, *check2;
   struct property *kl1, *kl2, *klt;
   struct valuelist *vl1, *vl2;
   char *vl1key;
   int i, j;
   int islop;
   int ival1, ival2;
   double pd, dslop, dval1, dval2;
   static struct valuelist mvl, svl;
   static struct property klm, kls;
   static char mkey[2], skey[2];

#ifdef TCL_NETGEN
   Tcl_Obj *proplist = NULL;
#endif

   // Set up static records representing property M = 1 and S = 1
   mkey[0] = 'M';
   mkey[1] = '\0';
   skey[0] = 'S';
   skey[1] = '\0';
   mvl.type = PROP_INTEGER;
   mvl.value.ival = 1;
   mvl.key = mkey;
   svl.type = PROP_INTEGER;
   svl.value.ival = 1;
   svl.key = skey;
   klm.key = mkey;
   klm.type = PROP_INTEGER;
   klm.merge = 0;
   klm.pdefault.ival = 1;
   klm.slop.ival = 0;
   kls.key = skey;
   kls.type = PROP_INTEGER;
   kls.merge = 0;
   kls.pdefault.ival = 1;
   kls.slop.ival = 0;

   // Find length of second property list.  Create checklist to check
   // off each property that has been compared.
   for (j = 0;; j++) {
      vl2 = &(tp2->instance.props[j]);
      if (vl2->type == PROP_ENDLIST) break;
   }
   len2 = j;
   if (len2 > 0)
      check2 = (int *)CALLOC(len2, sizeof(int));
   else
      check2 = NULL;

   for (i = 0;;) {
      vl1 = &(tp1->instance.props[i]);
      if (vl1->type == PROP_ENDLIST) {
	 /* Any zeros in the check2 list are properties that	*/
	 /* are missing in the 1st circuit.  First check for M	*/
	 /* or S records that can be compared against an 	*/
	 /* implicit record of M = 1 or S = 1.  Then, any	*/
	 /* remaining entries are errors.			*/

	 for (j = 0; j < len2; j++) {
	    if (check2[j] == 0) {
               vl2 = &(tp2->instance.props[j]);
	       vl1 = &mvl;
	       if ((*matchfunc)(vl1->key, vl2->key)) break;
	       vl1 = &svl;
	       if ((*matchfunc)(vl1->key, vl2->key)) break;

	       /* Check if property is "of interest".	*/
	       kl2 = (struct property *)HashLookup(vl2->key, &(tc2->propdict));
	       if (kl2 != NULL) {

	          /* No match */
	          if (do_print) {
	             print_instances(tp1, inst1, tp2, inst2, mismatches == 0);
	             Fprintf(stdout, "Property %s in circuit2 has no matching "
				"property in circuit1\n",  vl2->key);
	          }
#ifdef TCL_NETGEN
	          if (do_list) {
	              Tcl_Obj *mpair = PropertyList(NULL, vl2);
		      if (!proplist) proplist = Tcl_NewListObj(0, NULL);
		      Tcl_ListObjAppendElement(netgeninterp, proplist, mpair);
	          }
#endif
	          if (rval != NULL) mismatches++;
	       }
	    }
	 }
	 if (j == len2) break;
      }
      else i++;
      if (vl1 == NULL) continue;
      if (vl1->key == NULL) continue;

      /* Check if this is a "property of interest". */
      kl1 = (struct property *)HashLookup(vl1->key, &(tc1->propdict));
      if (kl1 == NULL) {
	 if ((*matchfunc)(vl1->key, mvl.key))
	    kl1 = &klm;
	 else if ((*matchfunc)(vl1->key, svl.key))
	    kl1 = &kls;
	 else {
            if (j < len2) check2[j] = 1;	/* Mark as checked */
	    continue;
	 }
      }

      /* If the property is associated with a pin, then		*/
      /* determine if the pin is permutable;  If so, then	*/
      /* determine if the pins are swapped between the two	*/
      /* elements.  If so, then swap the property keys.		*/

      vl1key = vl1->key;
      if (kl1->pin != NULL) {
	 struct objlist *tob1, *tob2;
	 struct NodeList *nl1, *nl2;
	 struct property *kla;
	 struct valuelist *vla;
         int k;

	 nl1 = E1->nodelist;
	 for (tob1 = tc1->cell; tob1 && tob1->type == PORT; tob1 = tob1->next) {
	     if ((*matchfunc)(tob1->name, kl1->pin)) break;
	     nl1 = nl1->next;
	 }
	 if (tob1->type == PORT) {
	     /* Found the node list record corresponding to the given pin. */
	     /* Now find the pin corresponding to the matching node. */
	     nl2 = E2->nodelist;
	     for (tob2 = tc1->cell; tob2 && tob2->type == PORT; tob2 = tob2->next) {
		if (nl2->node->nodeclass == nl1->node->nodeclass) break;
	     	nl2 = nl2->next;
	     }
	     if (nl2->node->nodeclass == nl1->node->nodeclass) {
		 if (tob2 != tob1) {	/* Element pins were swapped */
		    /* Find the other property to swap with */
		    for (k = 0;; k++) {
         		vla = &(tp1->instance.props[k]);
	 		if (vla->type == PROP_ENDLIST) break;
			if (vla != vl1) {
	       		    kla = (struct property *)HashLookup(vla->key,
					&(tc1->propdict));
			    if (kla && kla->pin)
	     		        if ((*matchfunc)(tob2->name, kla->pin))
				    break;
			}
		    }
		    if (vla->type != PROP_ENDLIST) {
			/* Swap vla->key and vl1->key */
			vl1key = vla->key;
		    }
		 }
	     }
	 }
      }

      /* Find the matching property in vl2. */

      for (j = 0;; j++) {
         vl2 = &(tp2->instance.props[j]);
	 if (vl2->type == PROP_ENDLIST) break;
	 if (check2[j] == 0)
	    if ((*matchfunc)(vl1key, vl2->key)) break;
      }
      if (vl2->type == PROP_ENDLIST) {
	 /* Check against M and S records;  a missing M or S	*/
	 /* record is equivalent to M = 1 or S = 1.		*/

	 if (vl1 != &mvl)
	    if ((*matchfunc)(vl1key, mvl.key)) vl2 = &mvl;
	 if (vl1 != &svl)
	    if ((*matchfunc)(vl1key, svl.key)) vl2 = &svl;
      }
      if (vl2->type == PROP_ENDLIST) {
	 /* vl1 had a property of interest that was not found	*/
         /* in vl2, so mark this as a missing property error.	*/

         if (do_print) {
	    print_instances(tp1, inst1, tp2, inst2, mismatches == 0);
	    Fprintf(stdout, "Property %s in circuit1 has no matching "
			"property in circuit2\n",  vl1key);
	 }
#ifdef TCL_NETGEN
         if (do_list) {
             Tcl_Obj *mpair = PropertyList(vl1, NULL);
	     if (!proplist) proplist = Tcl_NewListObj(0, NULL);
	     Tcl_ListObjAppendElement(netgeninterp, proplist, mpair);
         }
#endif
	 if (rval != NULL) mismatches++;
      }
      else if (j < len2)
	 check2[j] = 1;		/* Mark property as checked */

      if (vl2 == NULL) continue;
      if (vl2->key == NULL) continue;

      /* Both device classes must agree on the properties to compare */
      kl2 = (struct property *)HashLookup(vl2->key, &(tc2->propdict));
      if (kl2 == NULL) {
         if (vl2 == &mvl)
	    kl2 = &klm;
	 else if (vl2 == &svl)
	    kl2 = &kls;
	 else if ((*matchfunc)(vl2->key, mvl.key))
	    kl2 = &klm;
	 else if ((*matchfunc)(vl2->key, svl.key))
	    kl2 = &kls;
	 else
	    continue;
      }

      /* Watch out for uninitialized entries in cell def */
      if (vl1->type == vl2->type) {
	 if (kl1->type == PROP_STRING && kl1->pdefault.string == NULL)
	    SetPropertyDefault(kl1, vl1);
	 if (kl2->type == PROP_STRING && kl2->pdefault.string == NULL)
	    SetPropertyDefault(kl2, vl2);
      }

      /* Promote properties as necessary to make sure they all match */
      if (kl1->type != vl1->type) PromoteProperty(kl1, vl1, tp1, tc1);
      if (kl2->type != vl2->type) PromoteProperty(kl2, vl2, tp2, tc2);

      /* If kl1 and kl2 types differ, choose one type to target. Prefer	*/
      /* double if either type is double, otherwise string.		*/

      if (kl1->type == PROP_DOUBLE)
	 klt = kl1;
      else if (kl2->type == PROP_DOUBLE)
	 klt = kl2;
      else if (kl1->type == PROP_INTEGER)
	 klt = kl1;
      else if (kl2->type == PROP_INTEGER)
	 klt = kl2;
      else if (kl1->type == PROP_STRING)
	 klt = kl1;
      else if (kl2->type == PROP_STRING)
         klt = kl2;
      else
	 klt = kl1;

      if (vl2->type != klt->type) PromoteProperty(klt, vl2, tp2, tc2);
      if (vl1->type != klt->type) PromoteProperty(klt, vl1, tp1, tc1);

      if (vl1->type != vl2->type) {
	 if (do_print && (vl1->type != vl2->type)) {
	    if (mismatches == 0)
		print_instances(tp1, inst1, tp2, inst2, mismatches == 0);

	    Fprintf(stdout, " %s circuit1: ", kl1->key);
	    switch (vl1->type) {
		case PROP_DOUBLE:
		case PROP_VALUE:
		    Fprintf(stdout, "%g", vl1->value.dval);
		    break;
		case PROP_INTEGER:
		    Fprintf(stdout, "%d", vl1->value.ival);
		    break;
		case PROP_STRING:
		    Fprintf(stdout, "\"%s\"", vl1->value.string);
		    break;
		case PROP_EXPRESSION:
		    Fprintf(stdout, "(unresolved expression)");
		    break;
	    }
	    Fprintf(stdout, "   ");
	    switch (vl2->type) {
		case PROP_DOUBLE:
		case PROP_VALUE:
		    Fprintf(stdout, "%g", vl2->value.dval);
		    break;
		case PROP_INTEGER:
		    Fprintf(stdout, "%d", vl2->value.ival);
		    break;
		case PROP_STRING:
		    Fprintf(stdout, "\"%s\"", vl2->value.string);
		    break;
		case PROP_EXPRESSION:
		    Fprintf(stdout, "(unresolved expression)");
		    break;
	    }
	    Fprintf(stdout, "  (property type mismatch)\n");
	 }
#ifdef TCL_NETGEN
         if (do_list) {
             Tcl_Obj *mpair = PropertyList(vl1, vl2);
	     if (!proplist) proplist = Tcl_NewListObj(0, NULL);
	     Tcl_ListObjAppendElement(netgeninterp, proplist, mpair);
         }
#endif
	 if (rval != NULL) mismatches++;
      }

      /* The values have the same type, but it may not be the type of	*/
      /* the property definition (klt), if they could not be promoted	*/
      /* to it (e.g., unresolved expressions, or strings that are not	*/
      /* numbers).  Compare according to the type of the values, and	*/
      /* use the tolerance of the definition only if the type agrees.	*/

      else switch (vl1->type) {
	 case PROP_DOUBLE:
	 case PROP_VALUE:
	    dval1 = vl1->value.dval;
	    dval2 = vl2->value.dval;

	    if ((klt->type == PROP_DOUBLE) || (klt->type == PROP_VALUE))
	       dslop = klt->slop.dval;
	    else
	       dslop = 0.0;
	    pd = PropertyDelta(dval1, dval2);
	    if (pd > dslop) {
	       if (do_print) {
		  if (mismatches == 0)
		     print_instances(tp1, inst1, tp2, inst2, mismatches == 0);
		  Fprintf(stdout, " %s circuit1: %g   circuit2: %g   ",
				kl1->key, dval1, dval2);
		  /* "delta" is the symmetric relative difference used	*/
		  /* for the comparison, which does not depend on which	*/
		  /* circuit is which.  For the user, also show the	*/
		  /* value in circuit2 relative to circuit1, if both	*/
		  /* values are non-zero and have the same sign.	*/
		  if (((dval1 > 0.0) && (dval2 > 0.0)) ||
				((dval1 < 0.0) && (dval2 < 0.0)))
		     Fprintf(stdout, "(circuit2 = %.4g%% of circuit1; "
				"delta=%.3g%%, cutoff=%.3g%%)\n",
				100 * dval2 / dval1, 100 * pd, 100 * dslop);
		  else if (isfinite(pd))
		     Fprintf(stdout, "(delta=%.3g%%, cutoff=%.3g%%)\n",
				100 * pd, 100 * dslop);
		  else
		     Fprintf(stdout, "\n");
	       }
#ifdef TCL_NETGEN
	       if (do_list) {
                  Tcl_Obj *mpair = PropertyList(vl1, vl2);
		  if (!proplist) proplist = Tcl_NewListObj(0, NULL);
	          Tcl_ListObjAppendElement(netgeninterp, proplist, mpair);
               }
#endif
	       if (rval != NULL) mismatches++;
	    }
	    break;
	 case PROP_INTEGER:
	    ival1 = vl1->value.ival;
	    ival2 = vl2->value.ival;

	    islop = (klt->type == PROP_INTEGER) ? klt->slop.ival : 0;
	    if (abs(ival1 - ival2) > islop) {
	       if (do_print) {
		  if (mismatches == 0)
		     print_instances(tp1, inst1, tp2, inst2, mismatches == 0);
		  Fprintf(stdout, " %s circuit1: %d   circuit2: %d   ",
				kl1->key, ival1, ival2);
		  if (ival1 > 0 && ival2 > 0)
		     Fprintf(stdout, "(delta=%d, cutoff=%d)\n",
				abs(ival1 - ival2), islop);
		  else
		     Fprintf(stdout, "\n");
	       }
#ifdef TCL_NETGEN
	       if (do_list) {
                  Tcl_Obj *mpair = PropertyList(vl1, vl2);
		  if (!proplist) proplist = Tcl_NewListObj(0, NULL);
	          Tcl_ListObjAppendElement(netgeninterp, proplist, mpair);
               }
#endif
	       if (rval != NULL) mismatches++;
	       else if (*(kl1->key + 1) == '\0') {
		  if (toupper(*kl1->key) == 'M')
		     mismatches = 1;
		  else if (toupper(*kl1->key) == 'S')
		     mismatches = 2;
	       }
	    }
	    break;
	 case PROP_STRING:
	    islop = (klt->type == PROP_STRING) ? (int)(klt->slop.dval + 0.5) : 0;
	    if (islop == 0) {
	       if (!(*matchfunc)(vl1->value.string, vl2->value.string)) {
		  if (do_print) {
		     if (mismatches == 0)
		        print_instances(tp1, inst1, tp2, inst2, mismatches == 0);
		     Fprintf(stdout, " %s circuit1: \"%s\"   "
				"circuit2: \"%s\"   (exact match req'd)\n",
				kl1->key, vl1->value.string,
				vl2->value.string);
		  }
#ifdef TCL_NETGEN
	          if (do_list) {
                     Tcl_Obj *mpair = PropertyList(vl1, vl2);
		     if (!proplist) proplist = Tcl_NewListObj(0, NULL);
	             Tcl_ListObjAppendElement(netgeninterp, proplist, mpair);
                  }
#endif
	          if (rval != NULL) mismatches++;
	       }
	    }
	    else {
	       if (strncasecmp(vl1->value.string, vl2->value.string, islop)) {
		  if (do_print) {
		     if (mismatches == 0)
		        print_instances(tp1, inst1, tp2, inst2, mismatches == 0);
		     Fprintf(stdout,  " %s circuit1: \"%s\"   "
				"circuit2: \"%s\"   (check to %d chars.)\n",
		      		kl1->key, vl1->value.string,
				vl2->value.string, islop);
		  }
#ifdef TCL_NETGEN
	          if (do_list) {
                     Tcl_Obj *mpair = PropertyList(vl1, vl2);
		     if (!proplist) proplist = Tcl_NewListObj(0, NULL);
	             Tcl_ListObjAppendElement(netgeninterp, proplist, mpair);
                  }
#endif
	          if (rval != NULL) mismatches++;
	       }
	    }
	    break;
	 case PROP_EXPRESSION:
	    /* Expressions could potentially be compared. . . */
	    if (do_print)
	       Fprintf(stdout,  " %s (unresolved expressions.)\n", kl1->key);
#ifdef TCL_NETGEN
	    if (do_list) {
               Tcl_Obj *mpair = PropertyList(vl1, vl2);
	       if (!proplist) proplist = Tcl_NewListObj(0, NULL);
	       Tcl_ListObjAppendElement(netgeninterp, proplist, mpair);
            }
#endif
	    if (rval != NULL) mismatches++;
	    break;
      }
      if ((vl1 == NULL && vl2 != NULL) || (vl1 != NULL && vl2 == NULL))
	 /* Different number of properties of interest */
	 if (rval) *rval = -1;
   }

   if (len2 > 0) FREE(check2);
   *count = mismatches;

#ifdef TCL_NETGEN
   return proplist;
#endif

}

/*--------------------------------------------------------------*/
/* A network of devices merged in series and parallel, as read	*/
/* from the tags of the property records (see GetRecordTag()).	*/
/* Each member of a group is either a single device or a group	*/
/* of the other type, so there is only one way to describe a	*/
/* network other than the order of the members.			*/
/*--------------------------------------------------------------*/

#define DEVICE	 'D'
#define PARALLEL 'P'
#define SERIES	 'S'

struct netgroup {
   char type;			/* DEVICE, PARALLEL, or SERIES */
   struct objlist *rec;		/* Property record (DEVICE only) */
   struct netgroup **member;	/* Array of members of the group */
   int count;			/* Number of members */
   int size;			/* Total number of devices */
};

/* Position of the parser */

struct netparse {
   struct objlist *rec;		/* Property record */
   char *tag;			/* Position in tag of the record */
};

static struct netgroup *new_group(char type, struct objlist *rec)
{
   struct netgroup *ng;

   ng = (struct netgroup *)CALLOC(1, sizeof(struct netgroup));
   ng->type = type;
   ng->rec = rec;
   ng->size = (type == DEVICE) ? 1 : 0;
   return ng;
}

static void free_group(struct netgroup *ng)
{
   int i;

   if (ng == NULL) return;
   for (i = 0; i < ng->count; i++) free_group(ng->member[i]);
   if (ng->member) FREE(ng->member);
   FREE(ng);
}

/* Add a member to a group.  If the member is a group of the same type,	*/
/* then add the members of that group instead.				*/

static void add_member(struct netgroup *ng, struct netgroup *member)
{
   struct netgroup **newlist;
   int i;

   if (member == NULL) return;
   if (member->type == ng->type) {
      for (i = 0; i < member->count; i++) add_member(ng, member->member[i]);
      member->count = 0;
      free_group(member);
      return;
   }
   /* The array is full whenever the count is a power of two */
   if ((ng->count & (ng->count - 1)) == 0) {
      newlist = (struct netgroup **)MALLOC(((ng->count == 0) ? 1 :
			2 * ng->count) * sizeof(struct netgroup *));
      for (i = 0; i < ng->count; i++) newlist[i] = ng->member[i];
      if (ng->member) FREE(ng->member);
      ng->member = newlist;
   }
   ng->member[ng->count++] = member;
   ng->size += member->size;
}

/* Replace a group that has only one member by the member */

static struct netgroup *simplify_group(struct netgroup *ng)
{
   struct netgroup *member = NULL;

   if (ng->count > 1) return ng;
   if (ng->count == 1) member = ng->member[0];
   ng->count = 0;
   free_group(ng);
   return member;
}

/* Return the next tag character, or DEVICE, or 0 at the end */

static char next_token(struct netparse *np)
{
   if ((np->rec == NULL) || (np->rec->type != PROPERTY)) return (char)0;
   return (*np->tag != '\0') ? *np->tag : DEVICE;
}

/* Read up to the end of a group */

static struct netgroup *parse_group(struct netparse *np)
{
   struct netgroup *series, *parallel;
   char token;

   series = new_group(SERIES, NULL);
   do {
      parallel = new_group(PARALLEL, NULL);
      while (1) {
	 token = next_token(np);
	 if (token == '(') {
	    np->tag++;
	    add_member(parallel, parse_group(np));
	    if (next_token(np) == ')') np->tag++;
	 }
	 else if (token == DEVICE) {
	    add_member(parallel, new_group(DEVICE, np->rec));
	    np->rec = np->rec->next;
	    if (np->rec && (np->rec->type == PROPERTY))
	       np->tag = GetRecordTag(np->rec);
	 }
	 else break;
      }
      add_member(series, simplify_group(parallel));
      if (token == '+') np->tag++;
   } while (token == '+');

   return simplify_group(series);
}

/*--------------------------------------------------------------*/
/* Compare the structure of two networks, not including the	*/
/* properties of the devices.  Return 0 if they are the same.	*/
/* The members of each group must be in the order set by	*/
/* order_group().						*/
/*--------------------------------------------------------------*/

static int compare_structure(struct netgroup *a, struct netgroup *b)
{
   int i, result;

   if (a->size != b->size) return (a->size < b->size) ? -1 : 1;
   if (a->type != b->type) return (a->type < b->type) ? -1 : 1;
   if (a->count != b->count) return (a->count < b->count) ? -1 : 1;
   if (a->count == a->size) return 0;		/* Devices only */
   for (i = 0; i < a->count; i++)
      if ((result = compare_structure(a->member[i], b->member[i])) != 0)
	 return result;
   return 0;
}

/* Sorting routine for order_group() */

struct grouporder {
   struct netgroup *ng;
   int idx;
};

static int compare_member(const void *p1, const void *p2)
{
   struct grouporder *g1 = (struct grouporder *)p1;
   struct grouporder *g2 = (struct grouporder *)p2;
   int result;

   result = compare_structure(g1->ng, g2->ng);
   return (result != 0) ? result : g1->idx - g2->idx;
}

/*--------------------------------------------------------------*/
/* Order the members of each group by their structure, so that	*/
/* all single devices come first.  Members with the same	*/
/* structure are left in their original order.			*/
/*--------------------------------------------------------------*/

static void order_group(struct netgroup *ng)
{
   struct grouporder *list;
   int i;

   if (ng->count == ng->size) return;		/* Devices only */
   for (i = 0; i < ng->count; i++)
      if (ng->member[i]->type != DEVICE) order_group(ng->member[i]);

   list = (struct grouporder *)MALLOC(ng->count * sizeof(struct grouporder));
   for (i = 0; i < ng->count; i++) {
      list[i].ng = ng->member[i];
      list[i].idx = i;
   }
   qsort(list, ng->count, sizeof(struct grouporder), compare_member);
   for (i = 0; i < ng->count; i++) ng->member[i] = list[i].ng;
   FREE(list);
}

/*--------------------------------------------------------------*/
/* Link the property records in the order of the network, and	*/
/* set the tags to match.  "tail" is the last record linked,	*/
/* and "tag" holds the tag for the next record.			*/
/*--------------------------------------------------------------*/

struct tagstring {
   char *str;
   int len;
   int size;
};

static void add_tag(struct tagstring *tag, char c)
{
   char *newstr;

   if (tag->len + 1 >= tag->size) {
      tag->size = 2 * tag->size + 16;
      newstr = (char *)MALLOC(tag->size);
      strcpy(newstr, (tag->str) ? tag->str : "");
      if (tag->str) FREE(tag->str);
      tag->str = newstr;
   }
   tag->str[tag->len++] = c;
   tag->str[tag->len] = '\0';
}

static void link_group(struct netgroup *ng, struct objlist **tail,
		struct tagstring *tag)
{
   int i;

   if (ng->type == DEVICE) {
      SetRecordTag(ng->rec, (tag->len > 0) ? tag->str : "");
      tag->len = 0;
      (*tail)->next = ng->rec;
      *tail = ng->rec;
      return;
   }
   for (i = 0; i < ng->count; i++) {
      if ((i > 0) && (ng->type == SERIES)) add_tag(tag, '+');
      if (ng->member[i]->type != DEVICE) add_tag(tag, '(');
      link_group(ng->member[i], tail, tag);
      if (ng->member[i]->type != DEVICE) add_tag(tag, ')');
   }
}

static void write_network(struct objlist *pre, struct netgroup *ng)
{
   struct objlist *tail, *last;
   struct tagstring tag;

   for (last = pre->next; last && (last->type == PROPERTY); last = last->next);
   tag.str = NULL;
   tag.len = tag.size = 0;
   tail = pre;
   link_group(ng, &tail, &tag);
   tail->next = last;
   if (tag.str) FREE(tag.str);
}

/*--------------------------------------------------------------*/
/* Read the network from the property records following "pre",	*/
/* and put the records in the order set by order_group().  In	*/
/* this order, all single devices in a group are next to each	*/
/* other.							*/
/*--------------------------------------------------------------*/

static struct netgroup *read_network(struct objlist *pre)
{
   struct netparse np;
   struct netgroup *ng;
   char token;

   np.rec = pre->next;
   np.tag = GetRecordTag(np.rec);
   ng = new_group(PARALLEL, NULL);
   while ((token = next_token(&np)) != (char)0) {
      if (token == ')') np.tag++;	/* Not expected;  ignore */
      else add_member(ng, parse_group(&np));
   }
   ng = simplify_group(ng);
   order_group(ng);
   write_network(pre, ng);
   return ng;
}

/*--------------------------------------------------------------*/
/* Information needed to check the properties of a device in	*/
/* circuit 1 against a device in circuit 2.			*/
/*--------------------------------------------------------------*/

struct matchinfo {
   struct nlist *tc1;
   struct nlist *tc2;
   struct Element *E1;
   struct Element *E2;
};

/* Structure used by match_members() */

struct run_pair {
   int left_to_right;		/* Partner of left member, or -1 */
   int right_to_left;		/* Partner of right member, or -1 */
   int from_left;		/* Left member that reached right member */
   int seen;			/* Root search that reached right member */
   int queue;			/* Search queue (of left members) */
};

static int match_members(struct netgroup *a, struct netgroup *b,
		struct matchinfo *mi, int *partner);

/*--------------------------------------------------------------*/
/* Return TRUE if two networks have the same structure and all	*/
/* of their devices can be paired such that their properties	*/
/* match, using the normal property checks			*/
/* (PropertyCheckMismatch()), including the tolerances.  The	*/
/* order of members of a group does not matter.			*/
/*--------------------------------------------------------------*/

static int match_network(struct netgroup *a, struct netgroup *b,
		struct matchinfo *mi)
{
   int count, result;

   if (compare_structure(a, b) != 0) return FALSE;
   if (a->type != DEVICE) return match_members(a, b, mi, NULL);

   result = 1;
   PropertyCheckMismatch(a->rec, mi->tc1, mi->E1->object->instance.name,
		b->rec, mi->tc2, mi->E2->object->instance.name,
		mi->E1, mi->E2, FALSE, FALSE, &count, &result);
   return ((count == 0) && (result >= 0)) ? TRUE : FALSE;
}

/*--------------------------------------------------------------*/
/*								*/
/* match_members:						*/
/*								*/
/* Find a one-to-one pairing of the members of group "a"	*/
/* (circuit 1) with the members of group "b" (circuit 2), which	*/
/* must have the same number of members.			*/
/*								*/
/* For each member in circuit 1, search (breadth-first) for an	*/
/* augmenting path:  If a compatible member in circuit 2 is	*/
/* already paired, then its partner may be moved to another	*/
/* compatible member.  Only the current pairing and the search	*/
/* path are kept, not a matrix of all compatible pairs.  The	*/
/* member in the same position is tried first, so that groups	*/
/* already in the same order are paired quickly.  The worst	*/
/* case takes on the order of n^3 property checks.		*/
/*								*/
/* Return TRUE if all members were paired, FALSE otherwise.	*/
/* If "partner" is not NULL, then pair as many as possible and	*/
/* set partner[i] to the index in "b" of the partner of member	*/
/* i of "a", or -1 if it has none.  The property records are	*/
/* not changed.							*/
/*--------------------------------------------------------------*/

static int match_members(struct netgroup *a, struct netgroup *b,
		struct matchinfo *mi, int *partner)
{
   struct run_pair *p;
   int i, j, root, head, tail, k, prev, n, found, matched = TRUE;

   n = a->count;
   p = (struct run_pair *)MALLOC(n * sizeof(struct run_pair));
   for (i = 0; i < n; i++)
      p[i].left_to_right = p[i].right_to_left = p[i].seen = -1;

   for (root = 0; root < n; root++) {
      p[0].queue = root;
      found = -1;
      for (head = 0, tail = 1; (head < tail) && (found < 0); head++) {
	 i = p[head].queue;

	 /* Try the member in the same position first */
	 for (k = 0, j = i; k < n; k++, j = (j + 1) % n) {
	    if (p[j].seen == root) continue;
	    if (!match_network(a->member[i], b->member[j], mi)) continue;
	    p[j].seen = root;
	    p[j].from_left = i;
	    if (p[j].right_to_left < 0) {
	       found = j;
	       break;
	    }
	    p[tail++].queue = p[j].right_to_left;
	 }
      }

      /* If no augmenting path was found, no complete pairing exists */
      if (found < 0) {
	 matched = FALSE;
	 if (partner == NULL) break;
      }

      /* Flip the pairings */
      for (j = found; j >= 0; j = prev) {
	 i = p[j].from_left;
	 prev = p[i].left_to_right;
	 p[i].left_to_right = j;
	 p[j].right_to_left = i;
      }
   }
   if (partner != NULL)
      for (i = 0; i < n; i++) partner[i] = p[i].left_to_right;
   FREE(p);
   return matched;
}

/*--------------------------------------------------------------*/
/* Put the members of network "b" in the same order as those	*/
/* in network "a" that they match, so that only the devices	*/
/* that do not match are reported as errors.  Both networks	*/
/* must have the same structure.				*/
/*--------------------------------------------------------------*/

static void align_network(struct netgroup *a, struct netgroup *b,
		struct matchinfo *mi)
{
   struct netgroup **list;
   int *partner;
   int i, j;

   if (a->type == DEVICE) return;

   partner = (int *)MALLOC(a->count * sizeof(int));
   list = (struct netgroup **)MALLOC(a->count * sizeof(struct netgroup *));
   match_members(a, b, mi, partner);
   for (i = 0; i < a->count; i++) {
      list[i] = NULL;
      if (partner[i] >= 0) {
	 list[i] = b->member[partner[i]];
	 b->member[partner[i]] = NULL;
      }
   }

   /* Pair the rest in order with members that have the same structure */

   for (i = 0; i < a->count; i++) {
      if (list[i] != NULL) continue;
      for (j = 0; j < a->count; j++)
	 if (b->member[j] && !compare_structure(a->member[i], b->member[j]))
	    break;
      list[i] = b->member[j];
      b->member[j] = NULL;
      align_network(a->member[i], list[i], mi);
   }
   FREE(b->member);
   b->member = list;
   FREE(partner);
}

/*--------------------------------------------------------------*/
/* A run is the set of all single devices in one group.		*/
/*--------------------------------------------------------------*/

struct netrun {
   char type;			/* PARALLEL or SERIES */
   int idx;			/* Position of first property record */
   int count;			/* Number of devices */
   int whole;			/* TRUE if there are no other members */
   int level;			/* Number of groups that contain this one */
};

/*----------------------------------------------------------------------*/
/* List all runs of more than one device, in order.  "runs" must have	*/
/* room for half as many runs as there are devices.			*/
/*----------------------------------------------------------------------*/

static void find_runs(struct netgroup *ng, int level, int *idx,
		struct netrun *runs, int *nruns)
{
   int i, n;

   if (ng->type == DEVICE) {
      (*idx)++;
      return;
   }
   for (n = 0; (n < ng->count) && (ng->member[n]->type == DEVICE); n++);
   if (n > 1) {
      runs[*nruns].type = ng->type;
      runs[*nruns].idx = *idx;
      runs[*nruns].count = n;
      runs[*nruns].whole = (n == ng->count);
      runs[*nruns].level = level;
      (*nruns)++;
   }
   for (i = 0; i < ng->count; i++)
      find_runs(ng->member[i], level + 1, idx, runs, nruns);
}

static struct netrun *get_runs(struct netgroup *ng, int *nruns)
{
   struct netrun *runs;
   int idx = 0;

   runs = (struct netrun *)MALLOC((ng->size / 2 + 1) * sizeof(struct netrun));
   *nruns = 0;
   find_runs(ng, 0, &idx, runs, nruns);
   return runs;
}

/*----------------------------------------------------------------------*/
/* Return the size of the largest run of the given type			*/
/*----------------------------------------------------------------------*/

static int largest_run(struct netrun *runs, int nruns, char type)
{
   int i, max = 1;

   for (i = 0; i < nruns; i++)
      if ((runs[i].type == type) && (runs[i].count > max)) max = runs[i].count;
   return max;
}

/*----------------------------------------------------------------------*/
/* Sort the property records of a run.  The tags stay in the same	*/
/* position.  Return the first record of the run.			*/
/*----------------------------------------------------------------------*/

static struct objlist *sort_run(struct objlist *pre, struct nlist *tc,
		struct netrun *run)
{
   struct objlist *ob, *first;
   char **tags;
   int i;

   for (first = pre, i = 0; i < run->idx; i++) first = first->next;

   tags = (char **)MALLOC(run->count * sizeof(char *));
   for (ob = first->next, i = 0; i < run->count; i++, ob = ob->next) {
      tags[i] = strsave(GetRecordTag(ob));
      SetRecordTag(ob, "");
   }
   if (run->type == SERIES)
      series_sort(first, tc, 0, run->count);
   else
      parallel_sort(first, tc, 0, run->count);

   for (ob = first->next, i = 0; i < run->count; i++, ob = ob->next) {
      SetRecordTag(ob, tags[i]);
      FreeString(tags[i]);
   }
   FREE(tags);
   return first->next;
}

/*----------------------------------------------------------------------*/
/* Combine devices that are the same, by adding up the values of "M"	*/
/* for devices in parallel, or "S" for devices in series.  "oruns" are	*/
/* the runs in the other circuit.  Return non-zero if anything was	*/
/* changed.								*/
/*----------------------------------------------------------------------*/

static int combine_same(struct objlist *pre, struct nlist *tc,
		struct netrun *runs, int nruns, struct netrun *oruns,
		int noruns)
{
   struct objlist *ob;
   int i, j, result, changed = 0;

   /* Last one first, because the position of runs after this one changes */

   for (i = nruns - 1; i >= 0; i--) {
      ob = sort_run(pre, tc, &runs[i]);
      result = PropertyOptimize(ob, tc, runs[i].count,
			(runs[i].type == SERIES), FALSE);
      if (result > 0)
	 changed += result;
      else if ((result < 0) && (runs[i].count >
			largest_run(oruns, noruns, runs[i].type))) {

	 /* Devices were not combined because they would have both	*/
	 /* M > 1 and S > 1.  Try to get rid of the other one.		*/

	 for (j = 0; j < runs[i].count; j++, ob = ob->next)
	    changed += PropertyOptimize(ob, tc, 1,
			(runs[i].type != SERIES), TRUE);
      }
   }
   return changed;
}

/*----------------------------------------------------------------------*/
/* Return the value of property "M" or "S" of a property record 	*/
/*----------------------------------------------------------------------*/

static int get_multiple(struct objlist *ob, char *key)
{
   struct valuelist *vl;

   for (vl = ob->instance.props; vl->type != PROP_ENDLIST; vl++) {
      if ((vl->key == NULL) || !(*matchfunc)(vl->key, key)) continue;
      if (vl->type == PROP_INTEGER) return vl->value.ival;
      if (vl->type == PROP_DOUBLE) return (int)(vl->value.dval + 0.5);
   }
   return 1;
}

/*----------------------------------------------------------------------*/
/* Combine the properties of devices that are not the same, as		*/
/* specified for each property (e.g., add resistances of devices in	*/
/* in series).  Do this only for groups at the given level that do not	*/
/* contain other groups;  the result can then be combined with other	*/
/* members of the containing group.					*/
/*									*/
/* Return non-zero if anything was changed.				*/
/*----------------------------------------------------------------------*/

static int combine_groups(struct objlist *pre, struct nlist *tc,
		struct netrun *runs, int nruns, int level)
{
   struct objlist *ob, *obn;
   int i, j, series, changed = 0;
   char *other;

   for (i = nruns - 1; i >= 0; i--) {
      if (!runs[i].whole || (runs[i].level != level)) continue;
      series = (runs[i].type == SERIES);
      other = (series) ? "M" : "S";
      ob = sort_run(pre, tc, &runs[i]);

      /* Each entry must be one device, not (for devices in series) a	*/
      /* number of devices in parallel.					*/

      for (obn = ob, j = 0; j < runs[i].count; j++, obn = obn->next) {
	 if (get_multiple(obn, other) > 1) {
	    PropertyOptimize(obn, tc, 1, !series, TRUE);
	    if (get_multiple(obn, other) > 1) break;
	    changed++;
	 }
      }
      if (j == runs[i].count)
	 changed += PropertyOptimize(ob, tc, runs[i].count, series, TRUE);
   }
   return changed;
}

/*----------------------------------------------------------------------*/
/* Return TRUE if any two devices in the same position in both		*/
/* networks have a different "M" or "S".				*/
/*----------------------------------------------------------------------*/

static int multiples_differ(struct objlist *ob1, struct objlist *ob2)
{
   for (; ob1 && ob2 && (ob1->type == PROPERTY) && (ob2->type == PROPERTY);
		ob1 = ob1->next, ob2 = ob2->next) {
      if (get_multiple(ob1, "M") != get_multiple(ob2, "M")) return TRUE;
      if (get_multiple(ob1, "S") != get_multiple(ob2, "S")) return TRUE;
   }
   return FALSE;
}

/*----------------------------------------------------------------------*/
/* Compare the series/parallel networks of two devices, each given by	*/
/* the property records following "pre1" and "pre2".			*/
/*									*/
/* First, find out if all devices can be paired one-to-one. 		*/
/* If not, then try again after combining devices which are the same.	*/
/* If the networks have a different structure after all such devices	*/
/* have been combined, then combine devices that are not the same, as	*/
/* specified by their properties, one level of the network at a time.	*/
/*									*/
/* Return one of the following:						*/
/*   NETWORK_MATCH:     All devices match.				*/
/*   NETWORK_MISMATCH:  The networks have a different structure.	*/
/*   NETWORK_ALIGNED:   The structure is the same.  Properties of	*/
/*			records in the same position are to be checked.	*/
/*   NETWORK_COMBINE:   Both are single devices or devices in		*/
/*			parallel.  Same as above, but "M" may still	*/
/*			be reduced.					*/
/*----------------------------------------------------------------------*/

#define NETWORK_MATCH	 0
#define NETWORK_MISMATCH 1
#define NETWORK_ALIGNED	 2
#define NETWORK_COMBINE	 3

static int PropertySortAndCombine(struct objlist *pre1, struct nlist *tp1,
		struct objlist *pre2, struct nlist *tp2,
		struct Element *E1, struct Element *E2)
{
   struct netgroup *ng1, *ng2;
   struct netrun *runs1, *runs2;
   struct matchinfo mi;
   int nruns1, nruns2, changed, result, level, i;
   int combine = FALSE;

   mi.tc1 = tp1;
   mi.tc2 = tp2;
   mi.E1 = E1;
   mi.E2 = E2;

   while (1) {
      ng1 = read_network(pre1);
      ng2 = read_network(pre2);

      if ((ng1->size == 1) && (ng2->size == 1)) {
	 result = (combine) ? NETWORK_ALIGNED : NETWORK_COMBINE;
	 break;
      }
      if (match_network(ng1, ng2, &mi)) {
	 result = NETWORK_MATCH;
	 break;
      }

      runs1 = get_runs(ng1, &nruns1);
      runs2 = get_runs(ng2, &nruns2);
      changed = combine_same(pre1, tp1, runs1, nruns1, runs2, nruns2);
      changed += combine_same(pre2, tp2, runs2, nruns2, runs1, nruns1);

      if (changed == 0) {
	 /* Use the order set by combine_same() */
	 free_group(ng1);
	 free_group(ng2);
	 ng1 = read_network(pre1);
	 ng2 = read_network(pre2);

	 if (!combine && (ng1->type != SERIES) && (ng2->type != SERIES) &&
			((ng1->type == DEVICE) || (ng1->count == ng1->size)) &&
			((ng2->type == DEVICE) || (ng2->count == ng2->size)))
	    result = NETWORK_COMBINE;
	 else if (compare_structure(ng1, ng2) == 0) {
	    align_network(ng1, ng2, &mi);
	    write_network(pre2, ng2);
	    result = NETWORK_ALIGNED;
	 }
	 else
	    result = NETWORK_MISMATCH;

	 if ((result == NETWORK_MISMATCH) || ((result == NETWORK_ALIGNED) &&
			multiples_differ(pre1->next, pre2->next))) {

	    /* Start with the innermost groups, and stop when anything	*/
	    /* changes, so that no more devices are combined than	*/
	    /* needed for both networks to have the same structure.	*/

	    combine = TRUE;
	    level = 0;
	    for (i = 0; i < nruns1; i++)
	       if (runs1[i].level > level) level = runs1[i].level;
	    for (i = 0; i < nruns2; i++)
	       if (runs2[i].level > level) level = runs2[i].level;
	    for (; (level >= 0) && (changed == 0); level--) {
	       changed = combine_groups(pre1, tp1, runs1, nruns1, level);
	       changed += combine_groups(pre2, tp2, runs2, nruns2, level);
	    }
	 }
      }
      FREE(runs1);
      FREE(runs2);
      if (changed == 0) break;
      free_group(ng1);
      free_group(ng2);
   }
   free_group(ng1);
   free_group(ng2);
   return result;
}

/*--------------------------------------------------------------*/
/* Dump a description of a device's series/parallel network	*/
/*--------------------------------------------------------------*/

void DumpNetwork(struct objlist *ob, int cidx)
{
    struct valuelist *vl;
    struct objlist *tp, *first;
    int i;

    for (tp = ob; tp && (tp->type != PROPERTY); tp = tp->next)
	if ((tp != ob) && (tp->type == FIRSTPIN))
	    return;

    if (tp == NULL) return;

    Fprintf(stdout, "Circuit %d instance %s network:\n", cidx, ob->instance.name);

    /* Print the structure of the network, e.g., "M1 || (M2 + M3)" */

    first = tp;
    if (tp->next && (tp->next->type == PROPERTY)) {
	char *tag, *name;
	int depth = 0, start = TRUE;

	Fprintf(stdout, " ");
	for (; tp && (tp->type == PROPERTY); tp = tp->next) {
	    for (tag = GetRecordTag(tp); *tag != '\0'; tag++) {
		if (*tag == '+') {
		    Fprintf(stdout, " + ");
		    start = TRUE;
		}
		else if (*tag == ')') {
		    Fprintf(stdout, ")");
		    depth--;
		}
		else if (*tag == '(') {
		    Fprintf(stdout, (start) ? "(" : " || (");
		    start = TRUE;
		    depth++;
		}
	    }
	    name = record_name(tp, ob->instance.name);
	    Fprintf(stdout, "%s%s", (start) ? "" : " || ", name);
	    FreeString(name);
	    start = FALSE;
	}
	while (depth-- > 0) Fprintf(stdout, ")");
	Fprintf(stdout, "\n");
    }

    for (tp = first; tp && (tp->type == PROPERTY); tp = tp->next) {
	if (IsRecordNamed(tp)) {
	    char *name = record_name(tp, ob->instance.name);
	    Fprintf(stdout, " %s:\n", name);
	    FreeString(name);
	    print_merged(cidx, tp, ob->instance.name);
	}
	for (i = 0;; i++) {
	    vl = &(tp->instance.props[i]);
	    if (vl->type == PROP_ENDLIST) break;
	    if (!strcmp(vl->key, "_tag")) continue;	/* Printed above */
	    Fprintf(stdout, "  %s = ", vl->key); 
	    switch(vl->type) {
		case PROP_STRING:
		    Fprintf(stdout, "%s\n", vl->value.string); 
		    break;
		case PROP_INTEGER:
		    Fprintf(stdout, "%d\n", vl->value.ival); 
		    break;
		case PROP_DOUBLE:
		case PROP_VALUE:
		    Fprintf(stdout, "%g\n", vl->value.dval); 
		    break;
		case PROP_EXPRESSION:
		    Fprintf(stdout, "(expression)\n");
		    break;
	    }
	}
    }
}

/*--------------------------------------------------------------*/
/* Call DumpNetwork() on each device in the object list		*/
/*--------------------------------------------------------------*/

void DumpNetworkAll(char *model, int file)
{
    struct nlist *tp;
    struct objlist *ob;

    if ((tp = LookupCellFile(model, file)) == NULL) {
	Printf("Cell: %s does not exist.\n", model);
    }
    for (ob = tp->cell; ob; ob = ob->next)
	if (ob->type == FIRSTPIN)
	    DumpNetwork(ob, file);
}

/*--------------------------------------------------------------*/
/* Compare the properties of two objects.  The passed values	*/
/* ob1 and ob2 are pointers to the first entry (firstpin) of	*/
/* each object.							*/
/*								*/
/* Return -1 on complete failure (should not happen), or	*/
/* return the number of mismatched properties (0 = perfect	*/
/* match of all properties, or there were no properties to	*/
/* compare).							*/
/*								*/
/* NOTE:  ob1 must belong to Circuit1, and ob2 must belong to	*/
/* Circuit2.  The calling procedure is responsble for ensuring	*/
/* that this is true.						*/
/*								*/
/* NOTE:  This routine assumes that if file1 == file2 or if	*/
/* file2 != Circuit1->graph, then "do_print" is FALSE.  It 	*/
/* hard-codes "Circuit 1" and "Circuit 2" in most print		*/
/* statements.  file1 == file2 only when checking properties	*/
/* for symmetry breaking, where nothing is printed.		*/
/*--------------------------------------------------------------*/

#ifdef TCL_NETGEN
Tcl_Obj *
#else
void
#endif
PropertyMatch(struct Element *E1, struct Element *E2,
		int do_print, int do_list, int *retval)
{
   struct nlist *tc1, *tc2;
   struct objlist *ob1, *ob2, *tp1, *tp2, *obn1, *obn2, *tpc;
   struct property *kl1, *kl2;
   struct valuelist *vl1, *vl2;
   struct NodeList *nl1, *nl2;
   int file1, file2;
   int t1type, t2type, run1, run2;
   int i, mismatches = 0, checked_one, netresult;
   int rval = 1;
   char *inst1, *inst2, *name;
#ifdef TCL_NETGEN
   Tcl_Obj *proplist = NULL, *mpair, *mlist;
#endif

   ob1 = E1->object;
   ob2 = E2->object;

   file1 = E1->graph;
   file2 = E2->graph;

   tc1 = LookupCellFile(ob1->model.class, file1);
   tc2 = LookupCellFile(ob2->model.class, file2);

   if (tc1 == NULL || tc2 == NULL) {
      if (tc1 == NULL)
	 Fprintf(stdout, "Error:  Circuit %d device \"%s\" not found!\n",
		    file1, ob1->model.class);
      else
	 Fprintf(stdout, "Error:  Circuit %d device \"%s\" not found!\n",
		    file2, ob2->model.class);
#ifdef TCL_NETGEN
      return NULL;
#else
      return;
#endif
   }

   if (tc1->classhash != tc2->classhash) {
      *retval = -1;
#ifdef TCL_NETGEN
      return NULL;
#else
      return;
#endif
   }

   obn1 = ob1->next;
   obn2 = ob2->next;

   /* Find the first property record of each circuit.  obn1, obn2 are	*/
   /* the last device record before the properties for each device.	*/
   for (tp1 = ob1->next; (tp1 != NULL) && tp1->type > FIRSTPIN; tp1 = tp1->next)
      obn1 = tp1;
   for (tp2 = ob2->next; (tp2 != NULL) && tp2->type > FIRSTPIN; tp2 = tp2->next)
      obn2 = tp2;
   if (tp1 && ((tp1->type == FIRSTPIN) || (tp1->type == NODE)))
      tp1 = NULL;	/* tp1 had no properties */
   if (tp2 && ((tp2->type == FIRSTPIN) || (tp2->type == NODE)))
      tp2 = NULL;	/* tp2 had no properties */

   /* Check if there are any properties to match */

   if ((tp1 == NULL) && (tp2 == NULL)) {
      *retval = 0;
#ifdef TCL_NETGEN
      return NULL;
#else
      return;
#endif
   }
   t1type = (tp1 != NULL) ? tp1->type : 0;
   t2type = (tp2 != NULL) ? tp2->type : 0;

   if (tp1 == NULL)
      if (t2type != PROPERTY) {
         *retval = 0;
#ifdef TCL_NETGEN
         return NULL;
#else
         return;
#endif
      }
	
   if (tp2 == NULL)
      if (t1type != PROPERTY) {
         *retval = 0;
#ifdef TCL_NETGEN
         return NULL;
#else
         return;
#endif
      }

   // Sanity check---shouldn't happen
   if (tp1 && (t1type == PROPERTY) && (tp1->instance.props == NULL))
	t1type = UNKNOWN;
   if (tp2 && (t2type == PROPERTY) && (tp2->instance.props == NULL))
	t2type = UNKNOWN;

   if ((t1type != PROPERTY) && (t2type != PROPERTY)) {
      *retval = 0;
#ifdef TCL_NETGEN
      return NULL;
#else
      return;
#endif
   }

   /* Check for no-connect pins in merged devices on both sides.	*/
   /* Both sides should either have no-connects marked, or neither.	*/
   /* Permutable pins need to be handled correctly.			*/

   for (tp1 = ob1, tp2 = ob2, nl1 = E1->nodelist; tp1 && tp2;
		tp1 = tp1->next, tp2 = tp2->next) {
      struct objlist *node1, *node2;

      if ((tp1 != ob1) && (tp1->type <= FIRSTPIN)) break;
      if ((tp2 != ob2) && (tp2->type <= FIRSTPIN)) break;

      /* A cell with no pins has a single placeholder pin "(no pins)"	*/
      /* that is not connected to any node.				*/
      if ((tp1->node < 0) || (tp2->node < 0)) {
	 nl1 = nl1->next;
	 continue;
      }

      if (file1 == Circuit1->file)
	 node1 = Circuit1->nodename_cache[tp1->node];
      else
	 node1 = Circuit2->nodename_cache[tp1->node];

      if (file2 == Circuit1->file)
         node2 = Circuit1->nodename_cache[tp2->node];
      else
         node2 = Circuit2->nodename_cache[tp2->node];

      if (node1->flags != node2->flags) {
	 struct objlist *tp2b; 

	 /* Find if there is permutable pin node with matching flags */
	 /* Note that this is not rigorous, and should be better handled. */

	 for (tp2b = ob2, nl2 = E2->nodelist; tp2b;
			tp2b = tp2b->next, nl2 = nl2->next) {
       	     if ((tp2b != ob2) && (tp2b->type <= FIRSTPIN)) break;
	     if (tp2b == tp2) continue;
	     if (tp2b->node < 0) continue;
	     if (nl2->pin_magic == nl1->pin_magic) {
      		 if (file2 == Circuit1->file)
		    node2 = Circuit1->nodename_cache[tp2b->node];
		 else
		    node2 = Circuit2->nodename_cache[tp2b->node];
	     }
	     if (node1->flags == node2->flags) break;
	 }
      }

      /* NOTE: A "no-connect" node (multiple no-connects represented by a
       * single node) has non-zero flags.  A non-node entry in the cache
       * implies a node with zero flags.
       */

      if (node1->flags != node2->flags) {
	 if (do_print) {
	    Fprintf(stdout, "  Parallelized instances disagree on pin connections.\n");
	    Fprintf(stdout, "    Circuit1 instance %s pin %s connections are %s (%d)\n",
		    tp1->instance.name, node1->name,
		    (node1->flags == 0) ? "tied together" : "no connects",
		    node1->flags);
	    Fprintf(stdout, "    Circuit2 instance %s pin %s connections are %s (%d)\n",
		    tp2->instance.name, node2->name,
		    (node2->flags == 0) ? "tied together" : "no connects",
		    node2->flags);
	 }
	 mismatches++;
      }

      nl1 = nl1->next;
   }

   // Attempt to organize devices by series and parallel combination.
   // If all property records were matched one-to-one, then there is
   // nothing more to check.  If the networks are different, then there
   // are no corresponding records to check.

   netresult = NETWORK_COMBINE;
   if ((t1type == PROPERTY) && (t2type == PROPERTY))
      netresult = PropertySortAndCombine(obn1, tc1, obn2, tc2, E1, E2);

   if ((netresult == NETWORK_MATCH) || (netresult == NETWORK_MISMATCH)) {
      if (netresult == NETWORK_MISMATCH) {
	 if (do_print) {
	    Fprintf(stdout, "Circuit 1 parallel/series network does not match"
			" Circuit 2\n");
	    DumpNetwork(ob1, 1);
	    DumpNetwork(ob2, 2);
	 }
	 mismatches++;
      }
      *retval = mismatches;
#ifdef TCL_NETGEN
      return NULL;
#else
      return;
#endif
   }

   // PropertySortAndCombine can move the first property, so recompute it
   // for each circuit.

   tp1 = tp2 = NULL;
   if (t1type == PROPERTY)
      for (tp1 = ob1; (tp1 != NULL) && tp1->type >= FIRSTPIN; tp1 = tp1->next);
   if (t2type == PROPERTY)
      for (tp2 = ob2; (tp2 != NULL) && tp2->type >= FIRSTPIN; tp2 = tp2->next);

   // Find name for printing, removing leading slash if needed.

   inst1 = ob1->instance.name;
   if (*inst1 == '/') inst1++;
   inst2 = ob2->instance.name;
   if (*inst2 == '/') inst2++;

   checked_one = FALSE;
   while(1) {
      if ((t1type != PROPERTY) && (checked_one == TRUE)) {
	 // t2 has more property records than t1, and they did not get
	 // merged equally by PropertySortAndCombine().
	 if (do_print) {
	    Fprintf(stdout, "Circuit 1 parallel/series network does not match"
			" Circuit 2\n");
	    DumpNetwork(ob1, 1);
	    DumpNetwork(ob2, 2);
	 }
	 mismatches++;
      }
      else if (t1type != PROPERTY) {
	 // t1 has no properties.  See if t2's properties are required
	 // to be checked.  If so, flag t2 instance as unmatched

	 for (i = 0;; i++) {
	    vl2 = &(tp2->instance.props[i]);
	    if (vl2->type == PROP_ENDLIST) break;
	    if (vl2 == NULL) continue;
	    if (vl2->key == NULL) continue;

	    // Allowed for one instance to be missing "M" or "S" if the other
	    // has value 1.
	    if (!(*matchfunc)(vl2->key, "M") && !(*matchfunc)(vl2->key, "S")) {
	        kl2 = (struct property *)HashLookup(vl2->key, &(tc2->propdict));
	    	if (kl2 != NULL)
		    break;	// Property is required
	    }
	    else if ((vl2->type == PROP_INTEGER) && (vl2->value.ival != 1))
		break;	// Property M != 1 or S != 1 is a mismatch.
	    else if ((vl2->type == PROP_DOUBLE) && (vl2->value.dval != 1))
		break;	// Property M != 1 or S != 1 is a mismatch.
	 }
	 if (vl2->type != PROP_ENDLIST) {
	    mismatches++;
	    if (do_print) {
		name = record_name(tp2, inst2);
		if (vl2 && vl2->key)
		    Fprintf(stdout, "Circuit 2 %s instance %s property"
				" \"%s\" has no match in circuit 1.\n",
				Circuit2->name, name, vl2->key);
		else
		    Fprintf(stdout, "Circuit 2 %s instance %s has no"
				" property match in circuit 1.\n",
				Circuit2->name, name);
		print_merged(2, tp2, inst2);
		FreeString(name);
	    }
#ifdef TCL_NETGEN
	    if (do_list) {
	        mpair = PropertyList(NULL, vl2);
		if (mpair) {
		   mlist = NewPropertyList(tp1, inst1, tp2, inst2);
		   Tcl_ListObjAppendElement(netgeninterp, mlist, mpair);
		   if (!proplist) proplist = Tcl_NewListObj(0, NULL);
		   Tcl_ListObjAppendElement(netgeninterp, proplist, mlist);
		}
	    }
#endif
	    rval = -1;
	 }
	 else
	    rval = 0;
      }
      else if ((t2type != PROPERTY) && (checked_one == TRUE)) {
	 // t1 has more property records than t2, and they did not get
	 // merged equally by PropertySortAndCombine().
	 if (do_print) {
	    Fprintf(stdout, "Circuit 2 parallel/series network does not match"
			" Circuit 1\n");
	    DumpNetwork(ob1, 1);
	    DumpNetwork(ob2, 2);
	 }
	 mismatches++;
      }
      else if (t2type != PROPERTY) {
	 // t2 has no properties.  See if t1's properties are required
	 // to be checked.  If so, flag t1 instance as unmatched

	 for (i = 0;; i++) {
	    vl1 = &(tp1->instance.props[i]);
	    if (vl1->type == PROP_ENDLIST) break;
	    if (vl1 == NULL) continue;
	    if (vl1->key == NULL) continue;

	    // Allowed for one instance to be missing "M" or "S" if the other
	    // has value 1.
	    if (!(*matchfunc)(vl1->key, "M") && !(*matchfunc)(vl1->key, "S")) {
	        kl1 = (struct property *)HashLookup(vl1->key, &(tc1->propdict));
	        if (kl1 != NULL)
		    break;	// Property is required
	    }
	    else if ((vl1->type == PROP_INTEGER) && (vl1->value.ival != 1))
		break;	// Property M != 1 or S != 1 is a mismatch.
	    else if ((vl1->type == PROP_DOUBLE) && (vl1->value.dval != 1))
		break;	// Property M != 1 or S != 1 is a mismatch.
	 }
	 if (vl1->type != PROP_ENDLIST) {
	    mismatches++;
	    if (do_print) {
		name = record_name(tp1, inst1);
		if (vl1 && vl1->key)
		    Fprintf(stdout, "Circuit 1 %s instance %s property"
				" \"%s\" has no match in circuit 2.\n",
				Circuit1->name, name, vl1->key);
		else
		    Fprintf(stdout, "Circuit 1 %s instance %s has no"
				" property match in circuit 2.\n",
				Circuit1->name, name);
		print_merged(1, tp1, inst1);
		FreeString(name);
	    }
#ifdef TCL_NETGEN
	    if (do_list) {
	        mpair = PropertyList(vl1, NULL);
		if (mpair) {
		   mlist = NewPropertyList(tp1, inst1, tp2, inst2);
		   Tcl_ListObjAppendElement(netgeninterp, mlist, mpair);
		   if (!proplist) proplist = Tcl_NewListObj(0, NULL);
		   Tcl_ListObjAppendElement(netgeninterp, proplist, mlist);
		}
	    }
#endif
	    rval = -1;
	 }
	 else
	    rval = 0;
      }
      else {
	 int multmatch = 0, count;
	 if (netresult == NETWORK_COMBINE)
	    PropertyCheckMismatch(tp1, tc1, inst1, tp2, tc2,
			inst2, E1, E2, FALSE, FALSE, &multmatch, NULL);
	 run1 = run2 = 0;
	 for (tpc = tp1; tpc && (tpc->type == PROPERTY); tpc = tpc->next) run1++;
	 for (tpc = tp2; tpc && (tpc->type == PROPERTY); tpc = tpc->next) run2++;

	 if (netresult != NETWORK_COMBINE) {
	    /* Combining was already done by PropertySortAndCombine() */
	 }
	 else if (multmatch == 2) {
	    /* Final attempt:  Reduce S to 1 on both devices */
	    PropertyOptimize(tp1, tc1, run1, TRUE, TRUE);
	    PropertyOptimize(tp2, tc2, run2, TRUE, TRUE);
	 }
	 else if ((multmatch == 1) || (run1 != run2)) {
	    /* Final attempt:  Reduce M to 1 on both devices */
	    PropertyOptimize(tp1, tc1, run1, FALSE, TRUE);
	    PropertyOptimize(tp2, tc2, run2, FALSE, TRUE);
	 }
#ifdef TCL_NETGEN
	 mlist =
#endif
	 PropertyCheckMismatch(tp1, tc1, inst1, tp2, tc2,
			inst2, E1, E2, do_print, do_list, &count, &rval);
	 mismatches += count;
#ifdef TCL_NETGEN
	 if (do_list && (mlist != NULL)) {
	    mpair = NewPropertyList(tp1, inst1, tp2, inst2);
	    Tcl_ListObjAppendList(netgeninterp, mpair, mlist);
	    if (!proplist) proplist = Tcl_NewListObj(0, NULL);
	    Tcl_ListObjAppendElement(netgeninterp, proplist, mpair);
	 }
#endif
      }

      /* Move to the next property record */

      if (tp1) tp1 = tp1->next;
      if (tp2) tp2 = tp2->next;
      t1type = (tp1) ? tp1->type : 0;
      t2type = (tp2) ? tp2->type : 0;
      if ((t1type != PROPERTY) && (t2type != PROPERTY)) break;
      checked_one = TRUE;
   }
 
   *retval = (rval < 0) ? rval : mismatches;

#ifdef TCL_NETGEN
   return proplist;
#endif
}

/*--------------------------------------------------------------*/
/* Check device properties of one element class against the	*/
/* other.  Use graph1 for the reference property names.		*/
/* EC is assumed to have only one element from each class.	*/
/* Automorphisms (element classes with multiple entries) are	*/
/* handled separately by re-partitioning the element class	*/
/* based on the property values.				*/
/*								*/
/* Return -1 on complete failure (bad element class), or else	*/
/* return the mismatch number determined by PropertyMatch()	*/
/*--------------------------------------------------------------*/

#ifdef TCL_NETGEN
Tcl_Obj *
#else
void
#endif
PropertyCheck(struct ElementClass *EC, int do_print, int do_list, int *rval)
{
   struct Element *E1, *E2, *Etmp;
#ifdef TCL_NETGEN
   Tcl_Obj *mpair;
#endif

   /* This element class should contain exactly two entries,	*/
   /* one belonging to each graph.				*/

   if (((E1 = EC->elements) == NULL) ||
	((E2 = EC->elements->next) == NULL) ||
	(E2->next != NULL) ||
	(E1->graph == E2->graph))
   {
      *rval = -1;
#ifdef TCL_NETGEN
      return NULL;
#else
      return;
#endif
   }

   if (E1->graph != Circuit1->file) {	/* Ensure that E1 is Circuit1 */
      Etmp = E1;
      E1 = E2;
      E2 = Etmp;
   }
#ifdef TCL_NETGEN
   return PropertyMatch(E1, E2, do_print, do_list, rval);
#else
   PropertyMatch(E1, E2, do_print, do_list, rval);
#endif
}

/*--------------------------------------------------------------*/
/* Print results of property checks				*/
/*--------------------------------------------------------------*/

void PrintPropertyResults(int do_list)
{
    int rval;
    struct ElementClass *EC;
#ifdef TCL_NETGEN

    if (do_list) {
       Tcl_Obj *proplist, *eprop;

       proplist = Tcl_NewListObj(0, NULL);
       for (EC = ElementClasses; EC != NULL; EC = EC->next) {
 	   eprop = PropertyCheck(EC, 1, 1, &rval);
	   if (eprop != NULL)
	      Tcl_ListObjAppendList(netgeninterp, proplist, eprop);
       }
       Tcl_SetVar2Ex(netgeninterp, "lvs_out", NULL,
			Tcl_NewStringObj("properties", -1),
			TCL_APPEND_VALUE | TCL_LIST_ELEMENT);
       Tcl_SetVar2Ex(netgeninterp, "lvs_out", NULL, proplist,
			TCL_APPEND_VALUE | TCL_LIST_ELEMENT);
    }
    else {
#endif

    for (EC = ElementClasses; EC != NULL; EC = EC->next)
 	PropertyCheck(EC, 1, 0, &rval);

#ifdef TCL_NETGEN
    }
#endif
}

/*--------------------------------------------------------------*/
/* Return the last pin of an instance, which is followed by its	*/
/* property records (if any).					*/
/*--------------------------------------------------------------*/

static struct objlist *last_pin(struct objlist *ob)
{
   while (ob->next && (ob->next->type > FIRSTPIN)) ob = ob->next;
   return ob;
}

/* Replace the property records of an instance */

static void restore_records(struct objlist *ob, struct objlist *records)
{
   struct objlist *nob;

   ob = last_pin(ob);
   while (ob->next && (ob->next->type == PROPERTY)) {
      nob = ob->next;
      ob->next = nob->next;
      FreeObject(nob);
   }
   for (nob = records; nob->next; nob = nob->next);
   nob->next = ob->next;
   ob->next = records;
}

/*--------------------------------------------------------------*/
/* Find out if the properties of two devices match, where the	*/
/* devices may not be the ones that correspond to each other.	*/
/* PropertyMatch() may combine the properties of devices that	*/
/* were merged in series or parallel, to make them match.  So	*/
/* if there are any, then put them back afterwards, or else	*/
/* they may no longer match the correct device.			*/
/*								*/
/* Return the result of PropertyMatch().			*/
/*--------------------------------------------------------------*/

int TrialPropertyMatch(struct Element *E1, struct Element *E2)
{
   struct objlist *rec1, *rec2, *save1 = NULL, *save2 = NULL;
   int result, merged;

   rec1 = last_pin(E1->object)->next;
   rec2 = last_pin(E2->object)->next;
   if (rec1 && (rec1->type != PROPERTY)) rec1 = NULL;
   if (rec2 && (rec2->type != PROPERTY)) rec2 = NULL;
   merged = (rec1 && rec1->next && (rec1->next->type == PROPERTY)) ||
		(rec2 && rec2->next && (rec2->next->type == PROPERTY));

   if (merged) {
      if (rec1) save1 = CopyObjList(rec1, 0);
      if (rec2) save2 = CopyObjList(rec2, 0);
   }
   PropertyMatch(E1, E2, FALSE, FALSE, &result);

   if (save1) restore_records(E1->object, save1);
   if (save2) restore_records(E2->object, save2);
   return result;
}

/*------------------------------------------------------*/
/* Structure and definitins used by derivedprops()	*/
/*------------------------------------------------------*/

enum DerivedType {area_type, perimeter_type};

typedef struct _derivedpropdata {
    struct nlist *cell;
    int fnum;
    char *pwidth;
    char *plength;
    enum DerivedType type;
} DerivedPropData;

/*------------------------------------------------------*/
/* derivedprops --- Callback function for a recursive	*/
/* search over all cells with a pointer clientdata.	*/
/* The pointer is a DerivedPropData structure that	*/
/* contains the information needed to determine how to	*/
/* generate an "area" or "perimeter" property based on	*/
/* the device length and width.				*/
/*------------------------------------------------------*/

struct nlist *derivedprops(struct hashlist *p, void *clientdata)
{
    struct nlist *ptr;
    struct objlist *ob;
    struct valuelist *vl, *newvlist;
    struct nlist *tc;
    struct property *prop;
    int i;
    double valuew, valuel, valuea = 0.0, valuep = 0.0;
    int haswidth = FALSE, haslength = FALSE;
    int hasarea = FALSE, hasperimeter = FALSE;

    DerivedPropData *dpd = (DerivedPropData *)clientdata;

    tc = dpd->cell;
    ptr = (struct nlist *)(p->ptr);
    if (ptr->file != tc->file) return NULL;

    /* Search all instances in the cell for properties, find those matching
     * the cell class to be modified, and create a new derived property for
     * area or perimeter for that instance.
     */

    for (ob = ptr->cell; ob; ob = ob->next) {
       if (ob->type == PROPERTY) {
	  if ((*matchfunc)(ob->model.class, tc->name)) {
	     haswidth = haslength = hasarea = hasperimeter = FALSE;
	     for (i = 0;; i++) {
		vl = &(ob->instance.props[i]);
		if (vl->type == PROP_ENDLIST) break;
		prop = (struct property *)HashLookup(vl->key, &(tc->propdict));
		if (prop != NULL) {
		    if ((*matchfunc)(vl->key, dpd->pwidth)) {
			haswidth = TRUE;
			if (vl->type == PROP_DOUBLE)
			    valuew = vl->value.dval;
			else if (vl->type == PROP_INTEGER)
			    valuew = (double)vl->value.ival;
			else
			   haswidth = FALSE;
		    }
		    else if ((*matchfunc)(vl->key, dpd->plength)) {
			haslength = TRUE;
			if (vl->type == PROP_DOUBLE)
			    valuel = vl->value.dval;
			else if (vl->type == PROP_INTEGER)
			    valuel = (double)vl->value.ival;
			else
			    haslength = FALSE;
		    }
		    else if ((dpd->type == area_type)
				&& ((*matchfunc)(vl->key, "area"))) {
			hasarea = TRUE;
		    }
		    else if ((dpd->type == perimeter_type)
				&& ((*matchfunc)(vl->key, "perimeter"))) {
			hasperimeter = TRUE;
		    }
		}
	     }
	     if (haslength && haswidth &&
		     ((dpd->type == area_type && !hasarea) ||
		      (dpd->type == perimeter_type && !hasperimeter))) {

		/* Once the property names for device width and length have
		 * been found, and the values recorded, add the area or
		 * perimeter value to the property list for the instance,
		 * unless the instance already has the property.
		 */
		newvlist = (struct valuelist *)CALLOC(i + 2, sizeof(struct valuelist));
		vl = &newvlist[i + 1];
		vl->key = NULL;
		vl->type = PROP_ENDLIST;
		vl->value.ival = 0;

		vl = &newvlist[i];
		if ((dpd->type == area_type) && (!hasarea)) {
		    valuea = valuew * valuel;
		    vl->key = strsave("area");
		    vl->type = PROP_DOUBLE;
		    vl->value.dval = valuea;
			
		} else if ((dpd->type == perimeter_type) && (!hasperimeter)) {
		    valuep = 2 * (valuew + valuel);
		    vl->key = strsave("perimeter");
		    vl->type = PROP_DOUBLE;
		    vl->value.dval = valuep;
		}
		for (--i; i >= 0; i--) {
		   vl = &newvlist[i];
		   vl->key = ob->instance.props[i].key;
		   vl->type = ob->instance.props[i].type;
		   vl->value = ob->instance.props[i].value;
		}
		FREE(ob->instance.props);
		ob->instance.props = newvlist;
	     }
	  }
       }
    }
    return NULL;
}

/*------------------------------------------------------*/
/* Create a new "area" or "perimeter" property in all	*/
/* instances of a given device, based on the specified	*/
/* names for the width and length parameters.		*/
/*------------------------------------------------------*/

void
DeriveProperty(struct nlist *tc, int fnum, char *pwidth, char *plength, 
	enum DerivedType type)
{
    DerivedPropData dpd;

    dpd.pwidth = pwidth;
    dpd.plength = plength;
    dpd.fnum = fnum;
    dpd.cell = tc;
    dpd.type = type;

    /* Create the new derived property in the cell. */
    if (type == area_type)
	PropertyDouble(tc->name, fnum, "area", 0.01, 0.0);    
    else if (type == perimeter_type)
	PropertyDouble(tc->name, fnum, "perimeter", 0.01, 0.0);    
    else
	return;

    /* Find all instances of the cell and add the derived property */
    RecurseCellHashTable2(derivedprops, (void *)(&dpd));
}

/*------------------------------------------------------*/
/* Create a new "area" property in all instances of a	*/
/* given device, based on the specified width and	*/
/* length parameter names.				*/
/*------------------------------------------------------*/

void
DeriveAreaProperty(struct nlist *tp, int fnum, char *pwidth, char *plength)
{
    DeriveProperty(tp, fnum, pwidth, plength, area_type);
}

/*------------------------------------------------------*/
/* Create a new "perimeter" property in all instances	*/
/* of a given device, based on the specified width and	*/
/* length parameter names.				*/
/*------------------------------------------------------*/

void
DerivePerimeterProperty(struct nlist *tp, int fnum, char *pwidth, char *plength)
{
    DeriveProperty(tp, fnum, pwidth, plength, perimeter_type);
}

/*----------------------------------------------------------------------*/
/* Callback function used by MatchPins					*/
/*----------------------------------------------------------------------*/

int reorderpins(struct hashlist *p, int file)
{
    struct nlist *ptr;
    struct nlist *tc2 = Circuit2;
    struct objlist *ob, *ob2, *firstpin, *oblast, *newob;
    int i, numports, *nodes, unordered, positional;
    char **names;

    ptr = (struct nlist *)(p->ptr);

    if (ptr->file != file) return 1;	/* Keeps the search going */

    /* Pull the port order from the cell and put it in a list	*/
    /* NOTE:  This method requires the use of "CleanupPins()"	*/
    /* to make sure that there are no unconnected ports, and	*/
    /* that there is a 1:1 match between the port lists of all	*/
    /* instances of both cells.					*/

    numports = 0;
    unordered = 0;
    ob2 = tc2->cell;
    while (ob2 && ob2->type == PORT) {
	if (ob2->model.port < 0) {
	    ob2->model.port = numports;
	    unordered = 1;
	}
	numports++;
	ob2 = ob2->next;
    }
    nodes = (int *)CALLOC(numports, sizeof(int));
    names = (char **)CALLOC(numports, sizeof(char *));

    if (unordered)
	Fprintf(stderr, "Ports of %s are unordered.  "
		"Ordering will be arbitrary.\n", tc2->name);

    for (ob = ptr->cell; ob != NULL; ) {
	if (ob->type == FIRSTPIN) {
	    if ((*matchfunc)(ob->model.class, tc2->name)) {
		char *sptr = ob->instance.name;
		if (*sptr == '/') sptr++;
		if (Debug == TRUE)
		   Fprintf(stdout, "Reordering pins on instance %s\n", sptr);

		firstpin = ob;
		positional = (PositionalPins && (firstpin->flags & PIN_POSITIONAL)) ?
			TRUE : FALSE;
		ob2 = tc2->cell;
		for (i = 0; i < numports; i++) {
		    if (ob2->model.port >= numports) {
			Fprintf(stderr, "Port number %d greater than number "
				"of ports %d\n", ob2->model.port + 1, numports);
		    }
		    else {
			/* An instance that was connected in order to the	*/
			/* placeholder keeps its nets in order, which is	*/
			/* the order of the pins of the cell definition.	*/
			/* Only the pin names are moved.			*/
		        nodes[positional ? i : ob2->model.port] = ob->node;
		        names[ob2->model.port] = ob->name;
		    }

		    oblast = ob;
		    ob = ob->next;
		    ob2 = ob2->next;
		    if (i < numports - 1) {
			if (ob == NULL || ob->type <= FIRSTPIN) {
			    Fprintf(stderr, "Instance of %s has only "
				"%d of %d ports\n",
				tc2->name, i + 1, numports);
		            if (ptr->flags & CELL_VERILOG) {
			       /* If parent cell is verilog, and the cells
			        * have been matched, then the instance can
			        * be assumed to be using an implicit pin.
			        */
			       Fprintf(stderr, "Assuming implicit verilog pin \"%s\".\n",
					ob2->name);
		   	       newob = (struct objlist *)CALLOC(1,
					sizeof(struct objlist));
			       newob->name = (char *)MALLOC(strlen(oblast->instance.name)
					+ strlen(ob2->name) + 2);
			       sprintf(newob->name, "%s/%s",
					oblast->instance.name, ob2->name);
			       newob->type = oblast->type + 1;
			       newob->model.class = strsave(oblast->model.class);
			       newob->instance.name = strsave(oblast->instance.name);
			       newob->flags = 0;
			       ptr->nodename_cache_maxnodenum++;
			       newob->node = ptr->nodename_cache_maxnodenum;
			       newob->next = ob;
			       oblast->next = newob;	/* Splice into object list */
			       /* Fill in the missing entries */
		               nodes[ob2->model.port] = newob->node;
		 	       names[ob2->model.port] = newob->name;
			       ob = newob;
		            }
			    else
			       break;
			}
			else if (ob2 == NULL || ob2->type != PORT) {
			    Fprintf(stderr, "Instance of %s has "
				"%d ports, expected %d\n",
				tc2->name, i + 1, numports);
			    break;
			}
		    }
		}
		
		ob = firstpin;
		for (i = 0; i < numports; i++) {
		   if (names[i] == NULL) {
		      ob->name = strsave("port_match_error");
		      ob->node = -1;
		   }
		   else {
		      ob->node = nodes[i];
		      ob->name = names[i];
		   }
		   HashPtrInstall(ob->name, ob, &(ptr->objdict));
		   ob = ob->next;
		   names[i] = NULL;
		   if (ob == NULL) break;	// Error message already output
		}
		if (positional) firstpin->flags &= ~PIN_POSITIONAL;
	    }
	    else
		ob = ob->next;
	}
	else
	    ob = ob->next;
    }

    FREE(nodes);
    FREE(names);
    return 1;		/* Continue the search. . . */
}

/*----------------------------------------------------------------------*/
/* Another callback function used by MatchPins				*/
/* Search through all instances of each cell, find matches for the	*/
/* cell passed through "clientdata", and add extra pins whereever an	*/
/* "UNKNOWN" type is found in the cell's pin list.			*/
/*									*/
/* Always return NULL to keep the search going.				*/
/*----------------------------------------------------------------------*/

struct nlist *addproxies(struct hashlist *p, void *clientdata)
{
    struct nlist *ptr;
    struct nlist *tc = (struct nlist *)clientdata;
    struct objlist *ob, *lob, *tob, *obn, *firstpin;
    int i, numnodes, maxnode;

    ptr = (struct nlist *)(p->ptr);
    if (ptr->file != tc->file) return NULL;	/* Keep going */

    // Count the largest node number used in the cell
    maxnode = -1;
    for (ob = ptr->cell; ob; ob = ob->next)
       if (ob->type >= FIRSTPIN || ob->type == NODE || ob->type == PORT)
	  if (ob->node >= maxnode)
	     maxnode = ob->node + 1;
    numnodes = maxnode;

    lob = NULL;
    ob = ptr->cell;
    while (ob != NULL) {
       while (ob && ob->type != FIRSTPIN) {
	  lob = ob;
	  ob = ob->next;
       }
       if (ob && ob->model.class != NULL) {
	  if (!(*matchfunc)(ob->model.class, tc->name)) {
	     lob = ob;
	     ob = ob->next;
	     continue;
	  }
       }
       if (ob == NULL) break;

       tob = tc->cell;
       i = FIRSTPIN;
       firstpin = ob;
       while (tob && (tob->type == PORT || tob->type == UNKNOWN)) {
	  if (tob->type == UNKNOWN) {
	     /* Do not do anything with (no pins) entries (in the reference cell) */
	     if (strcmp(tob->name, "proxy(no pins)")) {
		/* But if the target cell instance has proxy(no pins), then reuse
		 * the record and modify it.
		 */
	        if (ob && !strcmp(ob->name, "proxy(no pins)")) {
		   obn = ob;
		   FREE(ob->name);
		   obn->name = (char *)MALLOC(strlen(ob->instance.name)
				+ strlen(tob->name) + 2);
		   sprintf(obn->name, "%s/%s", ob->instance.name, tob->name);
		   ob = obn->next;
		}
		else {
		   obn = (struct objlist *)CALLOC(1, sizeof(struct objlist));
		   obn->name = (char *)MALLOC(strlen(firstpin->instance.name)
				+ strlen(tob->name) + 2);
		   sprintf(obn->name, "%s/%s", firstpin->instance.name, tob->name);
		   obn->instance.name = strsave(firstpin->instance.name);
		   obn->model.class = strsave(tc->name);
		   obn->next = ob;	// Splice into object list
		   lob->next = obn;
		}
		obn->type = i++;
		obn->node = numnodes++;
		lob = obn;

		// Hash the new pin record for "LookupObject()"
		HashPtrInstall(obn->name, obn, &(ptr->objdict));

		if (tob == tc->cell) {
		    // The new pin is now the instance's first pin:  rehash
		    // the instance in instdict
		    HashPtrInstall(firstpin->instance.name, obn, &(ptr->instdict));
		}
	     }
	     else {
		lob = ob;
		if (ob == NULL) {
		    Fprintf(stdout, "Error:  Premature end of pin list on "
			"instance %s.\n", firstpin->instance.name);
		    break;
		}
		ob->type = i++;
		ob = ob->next;
	     }
	  }
	  else if (ob == NULL) {
	     // This should not happen. . .
	     Fprintf(stdout, "Error:  Premature end of pin list on instance %s.\n",
			firstpin->instance.name);
	     break;
	  }
	  else {
	     lob = ob;
	     ob->type = i++;
	     if (ob->model.class == NULL) {
		ob->model.class = strsave(tc->name);
	     }
	     if (ob->instance.name == NULL) {
		ob->instance.name = strsave(firstpin->instance.name);
	     }
	     ob = ob->next;
	  }
	  tob = tob->next;
       }

       /* If none of the instance's pins was matched to a port of the	*/
       /* cell, then the instance has pins that the cell does not have,	*/
       /* and it would be found again here (and given more proxy pins)	*/
       /* without end.  Report the error and skip over the instance.	*/

       if (ob == firstpin) {
	  Fprintf(stderr, "Error:  Instance %s of %s has pins that are not "
			"in the cell definition.\n", firstpin->instance.name,
			tc->name);
	  do {
	     lob = ob;
	     ob = ob->next;
	  } while (ob && (ob->type > FIRSTPIN));
       }
    }

    /* Insert a record for each new node added to the cell */
    for (i = maxnode; i < numnodes; i++) {
       obn = (struct objlist *)CALLOC(1, sizeof(struct objlist));
       obn->node = i;
       obn->type = NODE;
       obn->model.class = NULL;
       obn->instance.name = NULL;
       obn->name = (char *)MALLOC(12);
       sprintf(obn->name, "dummy_%d", i);
       obn->next = NULL;
       lob->next = obn;
       lob = obn;
       HashPtrInstall(obn->name, obn, &(ptr->objdict));
    }

    // We messed with the node name list, so have to re-cache them
    if (maxnode < numnodes) CacheNodeNames(ptr);

    return NULL;	/* Keep the search going */
}

/*--------------------------------------------------------------*/
/* Declare that the device class "name1" is equivalent to class	*/
/* "name2".  This is the same as the above routine, except that	*/
/* the cells must be at the top	of the compare queue, and must	*/
/* already be proven equivalent by LVS.  Determine a pin	*/
/* correspondence, then modify all instances of "name2" to	*/
/* match all instances of "name1" by pin reordering.  If either	*/
/* cell has disconnected pins, they are shuffled to the	end of	*/
/* the pin list.  If two or more pins correspond to net		*/
/* automorphisms, then they are added to the list of permuted	*/
/* pins.							*/
/*								*/
/* NOTE:  This routine must not be called on any circuit pair	*/
/* that has not been matched.  If a circuit pair has been	*/
/* matched with automorphisms, then some pins may be matched	*/
/* arbitrarily.							*/
/*								*/
/* If "dolist" is 1, append the list representing the output	*/
/* (if any) to variable tcl_out, if it exists.			*/
/*								*/
/* Return codes:						*/
/*  2: Neither cell had pins, so matching is unnecessary	*/
/*  1: Exact match						*/
/*  0: Inexact match resolved by proxy pin insertion.		*/
/*--------------------------------------------------------------*/

int MatchPins(struct nlist *tc1, struct nlist *tc2, int dolist)
{
   char *cover, *ctemp;
   char *bangptr1, *bangptr2, *backslashptr1, *backslashptr2;
   struct objlist *ob1, *ob2, *obn, *obp, *ob1s, *ob2s, *obt;
   struct NodeClass *NC;
   struct Node *N1, *N2;
   int i, j, k, m, a, b, swapped, numnodes, numorig;
   int result = 1, haspins = 0, notempty = 0;
   int hasproxy1 = 0, hasproxy2 = 0;
   int needclean1 = 0, needclean2 = 0;
   int nomatch = 0;
   int blackbox;
   int P1, P2;
   int filenum = -1;
   int *correspond;
   char *ostr;
#ifdef TCL_NETGEN
   Tcl_Obj *mlist, *plist1, *plist2;
#endif

   if (tc1 == NULL) tc1 = Circuit1;
   if (tc2 == NULL) tc2 = Circuit2;

   /* A black box has no contents to compare, so its pins must all	*/
   /* match by name;  any pin without a match is an error.		*/
   blackbox = ((NodeClasses == NULL) || (tc1->flags & CELL_PLACEHOLDER) ||
		(tc2->flags & CELL_PLACEHOLDER)) ? TRUE : FALSE;

   for (ob2 = tc2->cell; ob2 != NULL; ob2 = ob2->next) {
      if (ob2->type != PORT) break;
      else haspins = 1;
      /* The model.port record for pins will be used to match the pin order
       * of the cells in each netlist.  Make sure the value is reset on
       * entering this subroutine.
       */
      ob2->model.port = -1;
   }
   numnodes = 0;
   for (ob1 = tc1->cell; ob1 != NULL; ob1 = ob1->next) {
      if (ob1->type != PORT) break;
      else haspins = 1;
      numnodes++;
   }

   if (haspins == 0) {
      // Neither cell has any ports, so this is probably a top-level
      // cell and there is nothing to do.
      return 2;
   }

   correspond = (int *)CALLOC((tc1->nodename_cache_maxnodenum + 1), sizeof(int));
   cover = (char *)CALLOC(numnodes, sizeof(char));
   numorig = numnodes;

#ifdef TCL_NETGEN
   if (dolist) {
      mlist = Tcl_NewListObj(0, NULL);
      plist1 = Tcl_NewListObj(0, NULL);
      plist2 = Tcl_NewListObj(0, NULL);
      Tcl_ListObjAppendElement(netgeninterp, mlist, plist1);
      Tcl_ListObjAppendElement(netgeninterp, mlist, plist2);
   }
#endif

   ostr = output_string_init();

   if (Debug == 0) {
       /* Format side-by-side comparison of pins */
       Fprintf(stdout, "\nSubcircuit pins:\n");
       output_string_print_header(ostr, tc1, tc2);
       output_string_print_divider(ostr, TRUE);
   }

   for (NC = NodeClasses; NC != NULL; NC = NC->next) {
      a = 0;
      for (N1 = NC->nodes; N1 != NULL; N1 = N1->next) {
         if (N1->graph == Circuit1->file) {
	    obn = N1->object;
	    if (IsPort(obn)) {
	       i = 0;
	       for (ob1 = tc1->cell; ob1 != NULL; ob1 = ob1->next, i++) {
	          if ((IsPort(ob1)) && (ob1->node == obn->node)) {
		     b = 0;
                     for (N2 = NC->nodes; N2 != NULL; N2 = N2->next) {
	                if (N2->graph != Circuit1->file) {
			   if (b == a) break;
			   else b++;
			}
	             }
	             if (N2 == NULL) {
			/* The node class has fewer nodes in circuit 2 than	*/
			/* in circuit 1, which happens when the netlists do	*/
			/* not match.  There is no corresponding node, so	*/
			/* report the pin as unmatched and keep going (do not	*/
			/* return early, or the rest of the pin list is lost).	*/

			if (Debug == 0) {
			   output_string_fill(ostr);
			   output_string_left(ostr, "%s", ob1->name);
			   output_string_right(ostr, "%s", "(no matching pin)");
			   output_string_print(ostr);
			}
			else {
			   Fprintf(stderr, "No netlist match for cell %s pin %s\n",
					tc1->name, ob1->name);
			}
#ifdef TCL_NETGEN
			if (dolist) {
			   Tcl_ListObjAppendElement(netgeninterp, plist1,
					Tcl_NewStringObj(ob1->name, -1));
			   Tcl_ListObjAppendElement(netgeninterp, plist2,
					Tcl_NewStringObj("(no matching pin)", -1));
			}
#endif
			result = 0;
			break;
		     }

		     obp = N2->object;
		     j = 0;
	             for (ob2 = tc2->cell; ob2 != NULL; ob2 = ob2->next, j++) {
			nomatch = FALSE;
	          	if ((IsPort(ob2)) && (ob2->node == obp->node)) {
			   if (Debug == 0) {
			      output_string_fill(ostr);
			      output_string_left(ostr, "%s", ob1->name);
			   }
			   if ((*matchfunc)(ob1->name, ob2->name)) {
			      if (Debug == 0)
				 output_string_right(ostr, "%s", ob2->name);
			   }
			   else {
			      /* Check remainder of ports to see if there is a name match on the
			       * same net number (multiple ports tied to the same net)
			       */
			      struct objlist *ob3;
			      for (ob3 = ob2->next, ++j; ob3 != NULL; ob3 = ob3->next, j++) {
				  if ((IsPort(ob3)) && (ob3->node == ob2->node)) {
				     if ((*matchfunc)(ob3->name, ob1->name)) {
				        ob2 = ob3;
					if (Debug == 0)
					   output_string_right(ostr, "%s", ob2->name);
					break;
				     }
				  }
			      }
			      if (ob3 == NULL) {
				 if (Debug == 0) {
				    if (ob2->model.port == -1)
				       output_string_right(ostr, "%s **Mismatch**",
						ob2->name);
				    else
				       output_string_right(ostr, "%s", "(no matching pin)");
				 }
				 nomatch = TRUE;
				 /* Pins with different names are on different nets,
				  * so this should trigger an error return code.
				  */
				 result = 0;
			      }
			   }

			   if (Debug == 0) {
			      output_string_print(ostr);
			   }
			   else if (nomatch) {
			      Fprintf(stderr, "No matching pin in cell %s for "
					"cell %s pin %s\n",
					tc2->name, tc1->name, ob1->name);
			   }
			   else {
			      Fprintf(stdout, "Circuit %s port %d \"%s\""
					" = cell %s port %d \"%s\"\n",
					tc1->name, i, ob1->name,
					tc2->name, j, ob2->name);
			   }
#ifdef TCL_NETGEN
			   if (dolist) {
		              Tcl_ListObjAppendElement(netgeninterp, plist1,
					Tcl_NewStringObj(ob1->name, -1));
			      if (nomatch)
		 		 Tcl_ListObjAppendElement(netgeninterp, plist2,
					Tcl_NewStringObj("(no matching pin)", -1));
			      else
				 Tcl_ListObjAppendElement(netgeninterp, plist2,
					Tcl_NewStringObj(ob2->name, -1));
			   }
#endif
			   ob2->model.port = i;		/* save order */
			   *(cover + i) = (char)1;

			   break;
			}
		     }
		     if (ob2 == NULL) {
			if (Debug == 0) {
			   // If first cell has no pins but 2nd cell
			   // does, then "no matching pin" entries will
			   // be generated for all pins in the 2nd cell,
			   // so don't print out the "no pins" entry.

			   if (strcmp(obn->name, "(no pins)")) {
			      output_string_fill(ostr);
			      output_string_left(ostr, "%s", obn->name);
			      output_string_right(ostr, "(no pin, node is %s)",
					obp->name);
			      output_string_print(ostr);
			   }
			}
			else {
		           Fprintf(stderr, "No matching pin in cell %s for "
					"cell %s pin %s\n",
					tc2->name, tc1->name, obn->name);
			}
#ifdef TCL_NETGEN
			if (dolist && strcmp(obn->name, "(no pins)")) {
		           Tcl_ListObjAppendElement(netgeninterp, plist1,
				Tcl_NewStringObj(obn->name, -1));
		           Tcl_ListObjAppendElement(netgeninterp, plist2,
				Tcl_NewStringObj("(no matching pin)", -1));
			}
#endif
			result = 0;

			/* Make a pass through circuit 1 to find out if	*/
			/* the pin really is connected to anything, or	*/
			/* has been left orphaned after flattening.  If	*/
			/* disconnected, set its node number to -2.	*/

			notempty = 0;
			for (obt = ob1->next; obt; obt = obt->next) {
			   if (obt->type >= FIRSTPIN) {
			      notempty = 1;
			      if (obt->node == ob1->node)
				 break;
			   }
			}
		        if ((obt == NULL) && (notempty == 1)) {
			   ob1->node = -2;	// Will run this through cleanuppins
			   needclean1 = 1;
			}
		     }
		     break;
		  }
	       }

	       if (ob1 == NULL) {
		  if (Debug == 0) {
		     output_string_fill(ostr);
		     output_string_left(ostr, "%s", obn->name);
		     output_string_right(ostr, "%s", "(no matching pin)");
		     output_string_print(ostr);
		  }
		  else {
		     Fprintf(stderr, "No netlist match for cell %s pin %s\n",
				tc1->name, obn->name);
		  }
#ifdef TCL_NETGEN
		  if (dolist) {
		     Tcl_ListObjAppendElement(netgeninterp, plist1,
				Tcl_NewStringObj(obn->name, -1));
		     Tcl_ListObjAppendElement(netgeninterp, plist2,
				Tcl_NewStringObj("(no matching pin)", -1));
		  }
#endif
		  result = 0;
	       }
	    }
	    a++;
	 }
      }
   }

   /* Do any unmatched pins have the same name? 		*/
   /* This should not happen if unconnected pins are eliminated	*/
   /* so apply only to black-box (CELL_PLACEHOLDER) entries.	*/ 
   /* (Semi-hack: Allow "!" global flag) */
   /* (Another semi-hack: Ignore the leading backslash in	*/
   /* backslash-escaped verilog names.  Removing the backslash	*/
   /* and ending space character is a common way to convert to	*/
   /* legal SPICE.						*/

   ob1 = tc1->cell;

   for (i = 0; i < numorig; i++) {
      bangptr1 = strrchr(ob1->name, '!');
      if (bangptr1 && (*(bangptr1 + 1) == '\0'))
         *bangptr1 = '\0';
      else bangptr1 = NULL;

      backslashptr1 = (*(ob1->name) == '\\') ? ob1->name + 1 : ob1->name;

      if (*(cover + i) == (char)0) {
	 j = 0;
         for (ob2 = tc2->cell; ob2 != NULL; ob2 = ob2->next) {
	    char *name1, *name2, *aptr1 = NULL, *aptr2 = NULL;
	    char delim1, delim2;

	    if (!IsPort(ob2)) break;

	    bangptr2 = strrchr(ob2->name, '!');
	    if (bangptr2 && (*(bangptr2 + 1) == '\0'))
	       *bangptr2 = '\0';
	    else bangptr2 = NULL;

   	    backslashptr2 = (*(ob2->name) == '\\') ? ob2->name + 1 : ob2->name;

	    name1 = backslashptr1;
	    name2 = backslashptr2;

	    /* Recognize proxy pins as matching unconnected pins */
	    if (!strncmp(name1, "proxy", 5) && (ob2->node == -1)) name1 +=5;
	    if (!strncmp(name2, "proxy", 5) && (ob1->node == -1)) name2 +=5;

	    /* Recognize an array as matching a non-array of the same	*/
	    /* name if the array is size 1.  There must be a better way	*/
	    /* to do this;  this method makes excessive calls to	*/
	    /* matchfunc().						*/

	    if ((tc1->flags & CELL_PLACEHOLDER) || (tc2->flags & CELL_PLACEHOLDER)) {
		aptr1 = get_array_delimiter(name1, &delim1);
		aptr2 = get_array_delimiter(name2, &delim2);

		if ((aptr1 != NULL) && (aptr2 == NULL)) {
		    *aptr1 = '\0';
		    if ((*matchfunc)(name1, name2)) {
			/* Check that name1 does not have another array
			 * component in ob1
			 */
			struct objlist *ob3;
			for (ob3 = tc1->cell; ob3; ob3 = ob3->next) {
			    if (!IsPort(ob3)) break;
			    if (ob3 == ob1) continue;
			    if (!strncmp(ob3->name, name1, strlen(name1)) &&
				  is_delimiter(*(ob3->name + strlen(name1)))) {
				*aptr1 = delim1;
				break;
			    }
			}
		    }
		}

		if ((aptr1 == NULL) && (aptr2 != NULL)) {
		    *aptr2 = '\0';
		    if ((*matchfunc)(name1, name2)) {
			/* Check that name2 does not have another array
			 * component in ob1
			 */
			struct objlist *ob3;
			for (ob3 = tc2->cell; ob3; ob3 = ob3->next) {
			    if (!IsPort(ob3)) break;
			    if (ob3 == ob2) continue;
			    if (!strncmp(ob3->name, name2, strlen(name2)) &&
				  is_delimiter(*(ob3->name + strlen(name2)))) {
				*aptr2 = delim2;
				break;
			    }
			}
		    }
		}
	    }

	    if ((*matchfunc)(name1, name2)) {

	       if (aptr1) *aptr1 = delim1;
	       if (aptr2) *aptr2 = delim2;

	       /* If both sides have unconnected nodes, then pins with	*/
	       /* matching names are an automatic match.  Otherwise, if	*/
	       /* matching black-box entries, then pins are always	*/
	       /* matched by name.					*/

	       if (((ob1->node == -1) && (ob2->node == -1)) ||
			(((tc1->flags & CELL_PLACEHOLDER) &&
			(tc2->flags & CELL_PLACEHOLDER)) ||
			(NodeClasses == NULL))) {

	          ob2->model.port = i;			/* save order */
	          *(cover + i) = (char)1;

	          if (Debug == 0) {
		     output_string_fill(ostr);
		     output_string_left(ostr, "%s", ob1->name);
		     output_string_right(ostr, "%s", ob2->name);
		     output_string_print(ostr);
	          }
	          else {
		     Fprintf(stdout, "Circuit %s port %d \"%s\""
				" = cell %s port %d \"%s\"\n",
				tc1->name, i, ob1->name,
				tc2->name, j, ob2->name);
	          }
#ifdef TCL_NETGEN
	          if (dolist) {
		     Tcl_ListObjAppendElement(netgeninterp, plist1,
				Tcl_NewStringObj(ob1->name, -1));
		     Tcl_ListObjAppendElement(netgeninterp, plist2,
				Tcl_NewStringObj(ob2->name, -1));
	          }
#endif
	          if (bangptr2) *bangptr2 = '!';
		  break;
	       }
	       else if ((ob1->node != -1) && (ob2->node != -1)) {
		  /* Check for the case of ports on both sides being shorted
		   * together.  That means that the nodes on both sides connect
		   * only to ports, that they connect to the same number of ports,
		   * and that each port pair has a matching name.
		   */
		  int onlyports = 1;
		  struct objlist *oba, *obb;
		  for (oba = tc1->cell; oba != NULL; oba = oba->next) {
		     if ((oba->node == ob1->node) && (oba->type != PORT)) {
			onlyports = 0;
			break;
		     } 
		  }
		  if (onlyports) {
		     for (obb = tc2->cell; obb != NULL; obb = obb->next) {
		        if ((obb->node == ob2->node) && (obb->type != PORT)) {
			   onlyports = 0;
			   break;
		        } 
		     }
		  }
		  if (onlyports) {
		     if ((correspond[ob1->node] == 0) || (correspond[ob1->node] == ob2->node)) {

		        correspond[ob1->node] = ob2->node;	/* remember corresponding node */
	                ob2->model.port = i;			/* save order */
	                *(cover + i) = (char)1;

	                if (Debug == 0) {
			   output_string_fill(ostr);
			   output_string_left(ostr, "%s", ob1->name);
			   output_string_right(ostr, "%s", ob2->name);
			   output_string_print(ostr);
	                }
	                else {
		           Fprintf(stdout, "Circuit %s port %d \"%s\""
					" = cell %s port %d \"%s\"\n",
				tc1->name, i, ob1->name,
				tc2->name, j, ob2->name);
	                }
#ifdef TCL_NETGEN
	                if (dolist) {
		           Tcl_ListObjAppendElement(netgeninterp, plist1,
					Tcl_NewStringObj(ob1->name, -1));
		           Tcl_ListObjAppendElement(netgeninterp, plist2,
					Tcl_NewStringObj(ob2->name, -1));
	                }
#endif
		     }
	             if (bangptr2) *bangptr2 = '!';
		     break;
		  }
		  else if (IsPort(ob1) && IsPort(ob2)) {
		     struct Permutation *permute1, *permute2;
		     struct objlist *ob1a = NULL, *ob2a = NULL;

		     /* Check the permutation list.  If any permutable pin
		      * matches, and both nodes equal the nodes of their
		      * pin permutations, then the pins also match.
		      */
		     for (permute1 = tc1->permutes; permute1; permute1 = permute1->next) {
			if ((*matchfunc)(ob1->name, permute1->pin1)) {
			   ob2a = LookupObject(permute1->pin2, tc2);
			   break;
			}
			else if ((*matchfunc)(ob1->name, permute1->pin2)) {
			   ob2a = LookupObject(permute1->pin1, tc2);
			   break;
			}
		     }
		     for (permute2 = tc2->permutes; permute2; permute2 = permute2->next) {
			if ((*matchfunc)(ob2->name, permute2->pin1)) {
			   ob1a = LookupObject(permute2->pin2, tc1);
			   break;
			}
			else if ((*matchfunc)(ob2->name, permute2->pin2)) {
			   ob1a = LookupObject(permute2->pin1, tc1);
			   break;
			}
		     }
		     if (ob1a && ob2a) {
			if ((ob1->node == ob1a->node) && (ob2->node == ob2a->node)) {
		           if ((correspond[ob1->node] == 0) ||
					(correspond[ob1->node] == ob2->node)) {
	                      ob2->model.port = i;			/* save order */
	                      *(cover + i) = (char)1;

	                      if (Debug == 0) {
				 output_string_fill(ostr);
				 output_string_left(ostr, "%s", ob1->name);
				 output_string_right(ostr, "%s", ob2->name);
				 output_string_print(ostr);
	                      }
	                      else {
		                 Fprintf(stdout, "Circuit %s port %d \"%s\""
					" = cell %s port %d \"%s\"\n",
					tc1->name, i, ob1->name,
					tc2->name, j, ob2->name);
	                      }
#ifdef TCL_NETGEN
	                      if (dolist) {
		                 Tcl_ListObjAppendElement(netgeninterp, plist1,
					Tcl_NewStringObj(ob1->name, -1));
		                 Tcl_ListObjAppendElement(netgeninterp, plist2,
					Tcl_NewStringObj(ob2->name, -1));
	                      }
#endif
		           }
	                   if (bangptr2) *bangptr2 = '!';
		           break;
			}
		     }
		  }
	       }
	    }
	    if (bangptr2) *bangptr2 = '!';
	    if (aptr1) *aptr1 = delim1;
	    if (aptr2) *aptr2 = delim2;
	    j++;
         }
      }
      ob1 = ob1->next;
      if (bangptr1) *bangptr1 = '!';
   }

   /* Find the end of the pin list in tc1, for adding proxy pins */

   for (ob1 = tc1->cell; ob1 != NULL; ob1 = ob1->next) {
      if (ob1 && ((ob1->next && ob1->next->type != PORT) || ob1->next == NULL))
	 break;
   }
   if (ob1 == NULL) ob1 = tc1->cell;	/* No ports */

   /* Assign non-matching pins in tc2 with real node	*/
   /* connections in the cell to the end.  Create pins	*/
   /* in tc1 to match.					*/

   for (ob2 = tc2->cell; ob2 != NULL; ob2 = ob2->next) {
      if (ob2->type != PORT) break;
      if (ob2->model.port == -1) {

	 /* Find this node in NodeClasses and find the corresponding
	  * net in the other circuit, if there is one (NOTE:  Needs
	  * refactoring;  should not be going through NodeClasses
	  * inside a loop.)
	  */
	 obn = NULL;
	 for (NC = NodeClasses; NC != NULL; NC = NC->next) {
	    for (N2 = NC->nodes; N2 != NULL; N2 = N2->next) {
	       if (N2->graph != Circuit1->file) {
		  obp = N2->object;
		  if (IsPort(obp) && (obp->node == ob2->node)) {
		     for (N1 = NC->nodes; N1 != NULL; N1 = N1->next) {
			if (N1->graph == Circuit1->file) {
			   obn = N1->object;
			}
		     }
		  }
	       }
	    }
	 }

	 if (Debug == 0) {
	    // See above for reverse case
	    if (strcmp(ob2->name, "(no pins)")) {
	       output_string_fill(ostr);
	       if (obn == NULL)
		  output_string_left(ostr, "%s", "(no matching pin)");
	       else
		  output_string_left(ostr, "(no pin, node is %s)",
					obn->name);
	       output_string_right(ostr, "%s", ob2->name);
	       output_string_print(ostr);
	    }
	 }
	 else {
	    Fprintf(stderr, "No netlist match for cell %s pin %s\n",
				tc2->name, ob2->name);
	 }

	 /* Before making a proxy pin, check to see if	*/
	 /* flattening instances has left a port with a	*/
	 /* net number that doesn't connect to anything	*/

         notempty = 0;
	 for (obt = ob2->next; obt; obt = obt->next) {
	    if (obt->type >= FIRSTPIN) {
               notempty = 1;
	       if (obt->node == ob2->node)
		  break;
	    }
	 }
	 if ((obt == NULL) && (notempty == 1)) {
	    ob2->node = -2;	// Will run this through cleanuppins
	    needclean2 = 1;

	    /* On the top level, missing pins are an error, even if	*/
	    /* they appear to match unconnected pins on the other side. */
	    if (CompareQueue == NULL)
		result = 0;

#ifdef TCL_NETGEN
            if (dolist) {
	       Tcl_ListObjAppendElement(netgeninterp, plist1,
			Tcl_NewStringObj("(no pin)", -1));
	       Tcl_ListObjAppendElement(netgeninterp, plist2,
			Tcl_NewStringObj(ob2->name, -1));
            }
#endif
	    continue;
	 }
	 else if ((notempty == 1) || (blackbox && strcmp(ob2->name, "(no pins)"))) {
	    /* Flag this as an error */
	    result = 0;
#ifdef TCL_NETGEN
            if (dolist) {
	       Tcl_ListObjAppendElement(netgeninterp, plist1,
			Tcl_NewStringObj("(no matching pin)", -1));
	       Tcl_ListObjAppendElement(netgeninterp, plist2,
			Tcl_NewStringObj(ob2->name, -1));
            }
#endif
	 }
	 ob2->model.port = numnodes++;	// Assign a port order

	 /* Add a proxy pin to tc1 */
	 /* Technically, this should have a matching net number. */
	 /* But nothing connects to it, so it is only needed to  */
	 /* make sure the "pin magic" numbers are correctly	 */
	 /* assigned to both cells.				 */

         obn = (struct objlist *)CALLOC(1, sizeof(struct objlist));
         obn->name = (char *)MALLOC(6 + strlen(ob2->name));
         sprintf(obn->name, "proxy%s", ob2->name);
         obn->type = UNKNOWN;
         // obn->model.port = -1;
         obn->instance.name = NULL;
         obn->node = -1;
	 if (ob1 == tc1->cell) {
	    obn->next = ob1;
	    tc1->cell = obn;
	 }
	 else {
            obn->next = ob1->next;
            ob1->next = obn;
	 }
         ob1 = obn;
	 hasproxy1 = 1;

	 HashPtrInstall(obn->name, obn, &(tc1->objdict));

	 /* (The pin was already listed as unmatched, above.) */
      }
   }

   /* Find the end of the pin list in tc2, for adding proxy pins */

   for (ob2 = tc2->cell; ob2 != NULL; ob2 = ob2->next) {
      if (ob2 && ((ob2->next && ob2->next->type != PORT) || ob2->next == NULL))
	 break;
   }
   if (ob2 == NULL) ob2 = tc2->cell;	/* No ports */

   /* If cell 2 has fewer nodes than cell 1, then add dummy (unconnected)  */
   /* pins to cell 2.  If these correspond to numbers missing in the match */
   /* sequence, then fill in the missing numbers.  Otherwise, add the	   */
   /* extra nodes to the end.						   */

   j = 0;
   for (i = 0; i < numorig; i++) {
      if (*(cover + i) == (char)1) continue;

      /* If the equivalent node in tc1 is not disconnected	*/
      /* (node != -1) then we should report a match error,	*/
      /* although this does not necessarily imply an error in	*/
      /* netlist connectivity.					*/ 

      ob1 = tc1->cell;
      for (k = i; k > 0 && ob1 != NULL; k--)
	 ob1 = ob1->next;

      if (ob1 == NULL || ob1->type != PORT || ob1->node >= 0) {
	 /* Check if ob1->node might really be disconnected */
	 for (obn = ob1->next; obn; obn = obn->next) {
	    if (obn->node == ob1->node) break;
	 }
	 if (obn == NULL) ob1->node = -1;	/* Make disconnected */
      }

      /* NOTE:  Previously kept the port if model.port is -1;  however,
       * all ports are -1 here so not sure why that was in there. . .
       *
       * The pins of a black box (a module or placeholder, or a cell with
       * no contents) are always kept:  they connect to nothing inside the
       * cell, but they are all there is to compare.
       */
      if (ob1 == NULL || ob1->type != PORT || ob1->node >= 0
		|| (ob1->node < 0 && ((tc1->class == CLASS_MODULE) ||
		(tc1->flags & CELL_PLACEHOLDER) || !HasContents(tc1)))) {

	 /* A black box pin with no match is an error */
	 if (blackbox && ob1 && strcmp(ob1->name, "(no pins)")) result = 0;

	 /* Add a proxy pin to tc2 */
         obn = (struct objlist *)CALLOC(1, sizeof(struct objlist));
         obn->node = -1;
	 if (ob1 == NULL) {
	    obn->name = (char *)MALLOC(15);
            sprintf(obn->name, "proxy%d", rand() & 0x3ffffff);
	 }
	 else {
            obn->name = (char *)MALLOC(6 + strlen(ob1->name));
            sprintf(obn->name, "proxy%s", ob1->name);
	 }
         obn->type = UNKNOWN;
         obn->model.port = (i - j);
         obn->instance.name = NULL;

	 if (ob2 == tc2->cell) {
	    obn->next = ob2;
	    tc2->cell = obn;
	 }
	 else {
            obn->next = ob2->next;
            ob2->next = obn;
	 }
         ob2 = obn;
	 hasproxy2 = 1;

	 HashPtrInstall(obn->name, obn, &(tc2->objdict));

	 /* If this is a black-box circuit, then the pin has not been output */
	 if (NodeClasses == NULL) {
	    output_string_fill(ostr);
	    output_string_left(ostr, "%s", ob1->name);
	    output_string_right(ostr, "%s", "(no matching pin)");
	    output_string_print(ostr);
	 }
      }

      else if (ob1 != NULL && ob1->type == PORT && ob1->node < 0) {
	 /* Disconnected node was not meaningful, has no pin match in	*/
	 /* the compared circuit, and so should be discarded.  This	*/
	 /* case is not output above, so do it here.			*/

	 output_string_fill(ostr);
	 output_string_left(ostr, "%s", ob1->name);
	 output_string_right(ostr, "%s", "(no matching pin)");
	 output_string_print(ostr);

	 ob1->node = -2;
	 needclean1 = 1;

	 /* Adjust numbering around removed node */
	 for (ob2s = tc2->cell; ob2s != NULL && ob2s->type == PORT; ob2s = ob2s->next) {
	    if (ob2s->model.port > (i - j)) ob2s->model.port--;
	 }
	 j++;
      }
   }
   FREE(cover);

   if (Debug == 0)
      output_string_print_divider(ostr, FALSE);

   /* Catch errors where disconnected ports get effectively hidden by	*/
   /* pin permutations.							*/

   if (result == 1) {
      int found = 0;
      for (NC = NodeClasses; NC != NULL; NC = NC->next) {
         P1 = P2 = 0;
         for (N1 = NC->nodes; N1 != NULL; N1 = N1->next) {
            if (N1->graph == Circuit2->file)
	       if (IsPort(N1->object)) P2++;
            if (N1->graph == Circuit1->file)
	       if (IsPort(N1->object)) P1++;
         }
         if (P1 != P2) {
	    if (found == 0)
	       Fprintf(stdout, "\nPort connection errors found:\n");
	    found = 1;
            for (N1 = NC->nodes; N1 != NULL; N1 = N1->next) {
	       obn = N1->object;

	       if (IsPort(obn))
	          Fprintf(stdout, "    %s (%d)\n", obn->name, N1->graph);
	       else
	          Fprintf(stdout, "    %s (%d) (no port)\n", obn->name, N1->graph);
	       if (N1->graph == Circuit1->file)
		   correspond[obn->node] = -1;
	    }
	 }
      }
      if (found == 1) Fprintf(stdout, "\n");
   }
   FREE(correspond);

   /* Run cleanuppins on circuit 1 */
   if (needclean1)
      CleanupPins(tc1->name, tc1->file);

   /* Add proxy pins to all instances of Circuit1 */

   if (hasproxy1) {
      RecurseCellHashTable2(addproxies, (void *)(tc1));
      CacheNodeNames(tc1);
   }

   /* Clean up "UNKNOWN" records from Circuit1 */

   for (obn = tc1->cell; obn; obn = obn->next) {
      if (obn->type == UNKNOWN) obn->type = PORT;
      else if (obn->type != PORT) break;
   }

   /* Run cleanuppins on circuit 2 */
   if (needclean2) {
      CleanupPins(tc2->name, tc2->file);
   }

   /* Add proxy pins to all instances of Circuit2 */

   if (hasproxy2) {
      RecurseCellHashTable2(addproxies, (void *)(tc2));
      CacheNodeNames(tc2);
   }

   /* Clean up "UNKNOWN" records from Circuit2 */

   for (obn = tc2->cell; obn; obn = obn->next) {
      if (obn->type == UNKNOWN) obn->type = PORT;
      else if (obn->type != PORT) break;
   }

   /* Check for ports that did not get ordered */
   for (obn = tc2->cell; obn && IsPort(obn); obn = obn->next) {
      if (obn->model.port == -1) {
	 if (obn->node == -1) {
	    // This only happens when pins have become separated from any net.
	 }
	 else {
	    // This should not happen. . .
	    Fprintf(stderr, "Error:  Connected pin %s (node %d) did not get "
			"ordered!\n", obn->name, obn->node);
	 }
      }
   }

   /* Reorder pins in Circuit2 instances to match Circuit1 */

   if (Circuit2 != NULL)
      filenum = Circuit2->file;
   else
      filenum = tc2->file;
   RecurseCellFileHashTable(reorderpins, filenum);

   /* Reorder pins in Circuit2 cell to match Circuit1		*/
   /* Unlike the instance records, the structures are swapped,	*/
   /* so the object hash pointers don't become invalid.		*/

   do {
      swapped = 0;
      obn = NULL;
      for (ob2 = tc2->cell; ob2 != NULL; ob2 = ob2->next) {
	 if (ob2->next != NULL && IsPort(ob2) && IsPort(ob2->next)) {
	    if (ob2->model.port > ob2->next->model.port) {
	       swapped++;
	       if (obn != NULL) {
		  obn->next = ob2->next;
	          ob2->next = ob2->next->next;
	          obn->next->next = ob2;
	       }
	       else {
		  tc2->cell = ob2->next;
	          ob2->next = ob2->next->next;
	          tc2->cell->next = ob2;
	       }
	       break;
	    }
	 }
	 obn = ob2;
      }
   } while (swapped > 0);

   /* Whether or not pins matched, reset ob2's pin indexes to 0 */

   for (ob2 = tc2->cell; ob2 != NULL; ob2 = ob2->next) {
      if (ob2->type != PORT) break;
      ob2->model.port = -1;
   }

#ifdef TCL_NETGEN
   /* Handle list output */

   if (dolist) {
      Tcl_SetVar2Ex(netgeninterp, "lvs_out", NULL,
			Tcl_NewStringObj("pins", -1),
			TCL_APPEND_VALUE | TCL_LIST_ELEMENT);
      Tcl_SetVar2Ex(netgeninterp, "lvs_out", NULL, mlist,
			TCL_APPEND_VALUE | TCL_LIST_ELEMENT);
   }
#endif

   FREE(ostr);
   return result;
}
