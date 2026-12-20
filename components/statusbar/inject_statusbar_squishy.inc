/*
 * Symmetric leading/trailing status bar alignment for DynamicSplit on dodge (480x1056 pt @ 3x).
 * Included by components/statusbar/inject_statusbar.c.
 *
 * Pure C only (objc_msgSend / sel_registerName / objc_getClass): compiled into both
 * libhakios-sb.dylib (SpringBoard) and libhakios-statusbar.dylib (apps) without UIKit/Foundation
 * or -fobjc-arc.
 *
 * Hooks -[STUIStatusBarRegionAxisSquishyLayout constraintsForDisplayItems:layoutGuides:inContainerItem:axis:]
 * and  -[_UIStatusBarRegionAxisSquishyLayout constraintsForDisplayItems:layoutGuides:inContainerItem:axis:].
 * For DynamicSplit horizontal regions (axis == 0), replaces the single inactive CenterX constraint
 * (multiplier == 1, secondItem == container) with a leading or trailing anchor pinned to
 * mainRegionsLayoutGuide.owningView.{leading,trailing}Anchor +/- SB_EDGE_MARGIN_PT (30.0 pt).
 */

#define SB_EDGE_MARGIN_PT 30.0
#define SB_PORTRAIT_MAX_W 700.0
#define SB_MAX_ANCESTOR_DEPTH 32

/* UIKit NSLayoutConstraint.h numeric enum values (pure C without UIKit headers). */
#define SB_NSLAYOUT_REL_EQUAL 0
#define SB_NSLAYOUT_ATTR_LEADING 5
#define SB_NSLAYOUT_ATTR_TRAILING 6
#define SB_NSLAYOUT_ATTR_CENTER_X 9

typedef id (*squishy_cons_fn)(id, SEL, id, id, id, long);

static Class g_squishy_cls[2];
static squishy_cons_fn g_orig_squishy[2];
static atomic_bool g_squishy_hooked[2];
static atomic_int g_squishy_logs;
static atomic_int g_squishy_skips;
static __thread int g_in_squishy_hook;

static const char *const g_squishy_names[2] = {
	"STUIStatusBarRegionAxisSquishyLayout",
	"_UIStatusBarRegionAxisSquishyLayout",
};

static bool
safe_get_bool0(id obj, const char *sel_name, bool *out)
{
	if (!obj)
		return false;
	SEL sel = sel_registerName(sel_name);
	Method m = class_getInstanceMethod(object_getClass(obj), sel);
	if (!m || method_getNumberOfArguments(m) != 2)
		return false;
	char rt[16];
	method_getReturnType(m, rt, sizeof(rt));
	if (rt[0] != 'B' && rt[0] != 'c')
		return false;
	*out = ((bool (*)(id, SEL))objc_msgSend)(obj, sel);
	return true;
}

static bool
safe_get_rect0(id obj, const char *sel_name, SBRect *out)
{
	if (!obj)
		return false;
	SEL sel = sel_registerName(sel_name);
	Method m = class_getInstanceMethod(object_getClass(obj), sel);
	if (!m || method_getNumberOfArguments(m) != 2)
		return false;
	char rt[64];
	method_getReturnType(m, rt, sizeof(rt));
	if (strncmp(rt, "{CGRect=", 8) != 0)
		return false;
	*out = ((SBRect (*)(id, SEL))objc_msgSend)(obj, sel);
	return true;
}

static id
item_to_view(id item)
{
	if (!item)
		return NULL;
	Class cls = object_getClass(item);
	if (class_getInstanceMethod(cls, sel_registerName("superview")))
		return item;
	id owner = safe_obj_call0(item, "owningView");
	if (owner && class_getInstanceMethod(object_getClass(owner), sel_registerName("superview")))
		return owner;
	return NULL;
}

static bool
safe_get_float0(id obj, const char *sel_name, float *out)
{
	if (!obj)
		return false;
	SEL sel = sel_registerName(sel_name);
	Method m = class_getInstanceMethod(object_getClass(obj), sel);
	if (!m || method_getNumberOfArguments(m) != 2)
		return false;
	char rt[16];
	method_getReturnType(m, rt, sizeof(rt));
	if (rt[0] != 'f')
		return false;
	*out = ((float (*)(id, SEL))objc_msgSend)(obj, sel);
	return true;
}

static bool
safe_set_float1(id obj, const char *sel_name, float val)
{
	if (!obj)
		return false;
	SEL sel = sel_registerName(sel_name);
	Method m = class_getInstanceMethod(object_getClass(obj), sel);
	if (!m || method_getNumberOfArguments(m) != 3)
		return false;
	char rt[16], a2[16];
	method_getReturnType(m, rt, sizeof(rt));
	method_getArgumentType(m, 2, a2, sizeof(a2));
	if (rt[0] != 'v' || a2[0] != 'f')
		return false;
	((void (*)(id, SEL, float))objc_msgSend)(obj, sel, val);
	return true;
}

static bool
has_common_ancestor(id a, id b)
{
	id va = item_to_view(a);
	id vb = item_to_view(b);
	if (!va || !vb)
		return false;

	id anc_a[SB_MAX_ANCESTOR_DEPTH];
	int na = 0;
	for (id cur = va; cur && na < SB_MAX_ANCESTOR_DEPTH; cur = safe_obj_call0(cur, "superview"))
		anc_a[na++] = cur;

	int nb = 0;
	for (id cur = vb; cur && nb < SB_MAX_ANCESTOR_DEPTH; cur = safe_obj_call0(cur, "superview"), nb++) {
		for (int i = 0; i < na; i++) {
			if (anc_a[i] == cur)
				return true;
		}
	}
	return false;
}

static id
make_edge_constraint(id group, id anchor_view, long alignment, double edge_margin)
{
	const char *anchor_sel = NULL;
	double constant = 0.0;

	if (alignment == 3) {
		/* Leading: group.leading = anchor_view.leading + edge_margin */
		anchor_sel = "leadingAnchor";
		constant = edge_margin;
	} else if (alignment == 4) {
		/* Trailing: group.trailing = anchor_view.trailing - edge_margin */
		anchor_sel = "trailingAnchor";
		constant = -edge_margin;
	} else {
		return NULL;
	}

	id group_anchor = safe_obj_call0(group, anchor_sel);
	id target_anchor = safe_obj_call0(anchor_view, anchor_sel);
	if (!group_anchor || !target_anchor)
		return NULL;

	SEL sel_eq = sel_registerName("constraintEqualToAnchor:constant:");
	Method meq = class_getInstanceMethod(object_getClass(group_anchor), sel_eq);
	if (!meq || method_getNumberOfArguments(meq) != 4)
		return NULL;
	char rt[16], a2[16], a3[16];
	method_getReturnType(meq, rt, sizeof(rt));
	method_getArgumentType(meq, 2, a2, sizeof(a2));
	method_getArgumentType(meq, 3, a3, sizeof(a3));
	if (rt[0] != '@' || a2[0] != '@' || a3[0] != 'd')
		return NULL;

	return ((id (*)(id, SEL, id, double))objc_msgSend)(group_anchor, sel_eq, target_anchor, constant);
}

static id
replace_constraint_at(id arr, unsigned long idx, id new_c)
{
	Class mcls = objc_getClass("NSMutableArray");
	if (!mcls)
		return arr;
	SEL sel_arr = sel_registerName("arrayWithArray:");
	Method marr = class_getClassMethod(mcls, sel_arr);
	if (!marr || method_getNumberOfArguments(marr) != 3)
		return arr;
	id mut = ((id (*)(id, SEL, id))objc_msgSend)((id)mcls, sel_arr, arr);
	if (!mut)
		return arr;
	SEL sel_rep = sel_registerName("replaceObjectAtIndex:withObject:");
	Method mrep = class_getInstanceMethod(object_getClass(mut), sel_rep);
	if (!mrep || method_getNumberOfArguments(mrep) != 4)
		return arr;
	((void (*)(id, SEL, unsigned long, id))objc_msgSend)(mut, sel_rep, idx, new_c);
	return mut;
}

static id
squishy_constraints_common(int slot, id self, SEL _cmd, id items, id guides, id container, long axis)
{
	squishy_cons_fn orig = g_orig_squishy[slot];
	id ret = orig ? orig(self, _cmd, items, guides, container, axis) : NULL;
	if (g_in_squishy_hook || !ret || !self)
		return ret;

	g_in_squishy_hook++;
	const char *cls_name = g_squishy_names[slot];
	long alignment = safe_long_call0(self, "alignment", -1);
	id delegate = safe_obj_call0(self, "dynamicHidingDelegate");
	const char *del_name = delegate ? class_getName(object_getClass(delegate)) : "(nil)";
	id main_guide = delegate ? safe_obj_call0(delegate, "mainRegionsLayoutGuide") : NULL;
	id anchor_view = main_guide ? safe_obj_call0(main_guide, "owningView") : NULL;
	SBRect bounds = { 0, 0, 0, 0 };
	bool has_bounds = anchor_view && safe_get_rect0(anchor_view, "bounds", &bounds);

	int log_n = atomic_load(&g_squishy_logs);
	if (axis != 0 || !container || !items || !main_guide || !anchor_view || !has_bounds ||
	    bounds.w <= 0.0 || bounds.w >= SB_PORTRAIT_MAX_W ||
	    (alignment != 3 && alignment != 4) ||
	    !delegate || strstr(del_name, "_DynamicSplit") == NULL) {
		int sn = atomic_fetch_add(&g_squishy_skips, 1);
		if (sn < 12) {
			SB_LOGF("sb_squishy skip %s align=%ld axis=%ld del=%s main=%p view=%p bounds=(%.1f,%.1f,%.1f,%.1f)",
			    cls_name, alignment, axis, del_name, main_guide, anchor_view,
			    bounds.x, bounds.y, bounds.w, bounds.h);
		}
		g_in_squishy_hook--;
		return ret;
	}

	SEL sel_cnt = sel_registerName("count");
	SEL sel_at = sel_registerName("objectAtIndex:");
	Class ccls = object_getClass(ret);
	if (!class_getInstanceMethod(ccls, sel_cnt) || !class_getInstanceMethod(ccls, sel_at)) {
		g_in_squishy_hook--;
		return ret;
	}

	unsigned long count = ((unsigned long (*)(id, SEL))objc_msgSend)(ret, sel_cnt);
	unsigned long center_idx = 0;
	int center_count = 0;
	id center_group = NULL;
	id orig_c = NULL;

	for (unsigned long i = 0; i < count; i++) {
		id c = ((id (*)(id, SEL, unsigned long))objc_msgSend)(ret, sel_at, i);
		if (!c)
			continue;
		long a1 = safe_long_call0(c, "firstAttribute", -1);
		long a2 = safe_long_call0(c, "secondAttribute", -1);
		if (a1 != SB_NSLAYOUT_ATTR_CENTER_X || a2 != SB_NSLAYOUT_ATTR_CENTER_X)
			continue;
		long rel = safe_long_call0(c, "relation", -99);
		if (rel != SB_NSLAYOUT_REL_EQUAL)
			continue;
		id second = safe_obj_call0(c, "secondItem");
		if (second != container)
			continue;
		double mult = 0.0;
		if (!safe_get_double0(c, "multiplier", &mult) || mult < 0.9999 || mult > 1.0001)
			continue;
		bool active = true;
		if (!safe_get_bool0(c, "isActive", &active) || active)
			continue;
		center_count++;
		center_idx = i;
		orig_c = c;
		center_group = safe_obj_call0(c, "firstItem");
	}

	if (center_count != 1 || !center_group || !orig_c) {
		int sn = atomic_fetch_add(&g_squishy_skips, 1);
		if (sn < 12) {
			SB_LOGF("sb_squishy skip %s align=%ld axis=%ld center_count=%d group=%p cnt=%lu bounds=(%.1f,%.1f,%.1f,%.1f)",
			    cls_name, alignment, axis, center_count, center_group, count,
			    bounds.x, bounds.y, bounds.w, bounds.h);
		}
		g_in_squishy_hook--;
		return ret;
	}

	/* Match dodge_compact_layout.inc:60-67: verify group has Leading and Trailing equalities. */
	bool has_leading = false;
	bool has_trailing = false;
	for (unsigned long i = 0; i < count; i++) {
		id c = ((id (*)(id, SEL, unsigned long))objc_msgSend)(ret, sel_at, i);
		if (!c)
			continue;
		if (safe_obj_call0(c, "firstItem") != center_group)
			continue;
		if (safe_long_call0(c, "relation", -99) != SB_NSLAYOUT_REL_EQUAL)
			continue;
		double mult = 0.0;
		if (!safe_get_double0(c, "multiplier", &mult) || mult < 0.9999 || mult > 1.0001)
			continue;
		long a1 = safe_long_call0(c, "firstAttribute", -1);
		long a2 = safe_long_call0(c, "secondAttribute", -1);
		if (a1 != a2)
			continue;
		if (a1 == SB_NSLAYOUT_ATTR_LEADING)
			has_leading = true;
		else if (a1 == SB_NSLAYOUT_ATTR_TRAILING)
			has_trailing = true;
	}
	if (!has_leading || !has_trailing) {
		int sn = atomic_fetch_add(&g_squishy_skips, 1);
		if (sn < 12) {
			SB_LOGF("sb_squishy skip %s align=%ld axis=%ld del=%s missing-edge lead=%d trail=%d cnt=%lu",
			    cls_name, alignment, axis, del_name, has_leading ? 1 : 0, has_trailing ? 1 : 0, count);
		}
		g_in_squishy_hook--;
		return ret;
	}

	/* Check container (not center_group, which is newly created with owningView == nil). */
	if (!has_common_ancestor(container, anchor_view)) {
		int sn = atomic_fetch_add(&g_squishy_skips, 1);
		if (sn < 12) {
			id cv = item_to_view(container);
			SB_LOGF("sb_squishy skip %s align=%ld axis=%ld del=%s cnt=%lu no-common-ancestor cont=%p(%s) cont_view=%p view=%p(%s)",
			    cls_name, alignment, axis, del_name, count,
			    container, class_getName(object_getClass(container)), cv,
			    anchor_view, class_getName(object_getClass(anchor_view)));
		}
		g_in_squishy_hook--;
		return ret;
	}

	id new_c = make_edge_constraint(center_group, anchor_view, alignment, SB_EDGE_MARGIN_PT);
	if (!new_c) {
		int sn = atomic_fetch_add(&g_squishy_skips, 1);
		if (sn < 12) {
			SB_LOGF("sb_squishy skip %s align=%ld make_edge_constraint failed", cls_name, alignment);
		}
		g_in_squishy_hook--;
		return ret;
	}

	float prio = 1000.0f;
	if (safe_get_float0(orig_c, "priority", &prio))
		(void)safe_set_float1(new_c, "setPriority:", prio);

	id updated = replace_constraint_at(ret, center_idx, new_c);
	if (updated == ret) {
		int sn = atomic_fetch_add(&g_squishy_skips, 1);
		if (sn < 12) {
			SB_LOGF("sb_squishy skip %s align=%ld replace_constraint_at failed", cls_name, alignment);
		}
		g_in_squishy_hook--;
		return ret;
	}

	int ln = atomic_fetch_add(&g_squishy_logs, 1);
	if (ln < 12 || log_n < 12) {
		SB_LOGF("sb_squishy applied#%d %s align=%ld(%s) w=%.1f margin=%.1f prio=%.1f cont=%s view=%s idx=%lu/%lu",
		    ln + 1, cls_name, alignment, alignment == 3 ? "lead" : "trail",
		    bounds.w, alignment == 3 ? SB_EDGE_MARGIN_PT : -SB_EDGE_MARGIN_PT, prio,
		    class_getName(object_getClass(container)),
		    class_getName(object_getClass(anchor_view)),
		    center_idx, count);
	}
	g_in_squishy_hook--;
	return updated;
}

static id
squishy_constraints_hook0(id self, SEL _cmd, id items, id guides, id container, long axis)
{
	return squishy_constraints_common(0, self, _cmd, items, guides, container, axis);
}

static id
squishy_constraints_hook1(id self, SEL _cmd, id items, id guides, id container, long axis)
{
	return squishy_constraints_common(1, self, _cmd, items, guides, container, axis);
}

static void
try_hook_squishy(void)
{
	static const squishy_cons_fn hooks[2] = {
		squishy_constraints_hook0,
		squishy_constraints_hook1,
	};
	SEL sel = sel_registerName("constraintsForDisplayItems:layoutGuides:inContainerItem:axis:");

	for (int i = 0; i < 2; i++) {
		if (atomic_load(&g_squishy_hooked[i]))
			continue;
		Class cls = objc_getClass(g_squishy_names[i]);
		if (!cls)
			continue;
		g_squishy_cls[i] = cls;
		Method m = own_instance_method(cls, sel);
		const char *types = m ? method_getTypeEncoding(m) : NULL;
		if (m && types && strcmp(types, "@48@0:8@16@24@32q40") == 0) {
			g_orig_squishy[i] = (squishy_cons_fn)method_getImplementation(m);
			method_setImplementation(m, (IMP)hooks[i]);
			atomic_store(&g_squishy_hooked[i], true);
			SB_LOGF("sb_squishy hooked %s -[constraintsForDisplayItems:...] (edge=%.1f pt)",
			    g_squishy_names[i], SB_EDGE_MARGIN_PT);
		} else {
			atomic_store(&g_squishy_hooked[i], true);
			SB_LOGF("sb_squishy skip %s enc=%s", g_squishy_names[i], types ? types : "missing");
		}
	}
}
