// SPDX-License-Identifier: MIT
// lbusd name registry (ownership queues), match rules and the lumen.Bus methods (docs/lbus.md §4).
#include "lbusd.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bname *name_find(const char *name)
{
    for (bname *n = g_bus.names; n; n = n->next)
        if (strcmp(n->name, name) == 0)
            return n;
    return NULL;
}

const char *name_owner_unique(const char *name)
{
    if (!name)
        return NULL;
    if (strcmp(name, LBUS_BUS_NAME) == 0)
        return LBUS_BUS_NAME;
    if (name[0] == ':') {
        bconn *c = conn_by_unique(name);
        return c ? c->unique : NULL;
    }
    bname *n = name_find(name);
    if (!n || n->count == 0)
        return NULL;
    bconn *c = conn_by_id(n->queue[0].conn_id);
    return c ? c->unique : NULL;
}

bconn *resolve_dest(const char *dest)
{
    const char *u = name_owner_unique(dest);
    return u && u[0] == ':' ? conn_by_unique(u) : NULL;
}

static void owner_changed(const char *name, bconn *old_owner, bconn *new_owner)
{
    bus_signal(NULL, "NameOwnerChanged",
               lbus_pack("sss", name, old_owner ? old_owner->unique : "", new_owner ? new_owner->unique : ""));
    if (old_owner && !old_owner->dead)
        bus_signal(old_owner->unique, "NameLost", lbus_pack("s", name));
    if (new_owner) {
        bus_signal(new_owner->unique, "NameAcquired", lbus_pack("s", name));
        activation_name_acquired(name);
    }
}

static void remove_from_queue(bname *n, int index)
{
    memmove(&n->queue[index], &n->queue[index + 1], (size_t)(n->count - index - 1) * sizeof(name_owner));
    n->count--;
}

static void name_delete_if_empty(bname *n)
{
    if (n->count)
        return;
    for (bname **pp = &g_bus.names; *pp; pp = &(*pp)->next) {
        if (*pp == n) {
            *pp = n->next;
            free(n->name);
            free(n->queue);
            free(n);
            return;
        }
    }
}

static int queue_insert(bname *n, int index, uint64_t conn_id, uint32_t flags)
{
    if (n->count == n->cap) {
        int ncap = n->cap ? n->cap * 2 : 4;
        name_owner *q = realloc(n->queue, (size_t)ncap * sizeof(*q));
        if (!q)
            return -1;
        n->queue = q;
        n->cap = ncap;
    }
    memmove(&n->queue[index + 1], &n->queue[index], (size_t)(n->count - index) * sizeof(name_owner));
    n->queue[index] = (name_owner){ conn_id, flags };
    n->count++;
    return 0;
}

static int request_name(bconn *c, const char *name, uint32_t flags)
{
    bname *n = name_find(name);
    if (!n) {
        n = calloc(1, sizeof(*n));
        if (!n || !(n->name = strdup(name))) {
            free(n);
            return -1;
        }
        n->next = g_bus.names;
        g_bus.names = n;
    }
    for (int i = 0; i < n->count; i++) {
        if (n->queue[i].conn_id != c->id)
            continue;
        if (i == 0) {
            n->queue[0].flags = flags; // owner may change its replacement policy
            return LBUS_NAME_ALREADY_OWNER;
        }
        remove_from_queue(n, i); // re-queue with the new flags below
        c->nnames--;
        break;
    }
    if (n->count == 0) {
        if (queue_insert(n, 0, c->id, flags) < 0)
            return -1;
        c->nnames++;
        owner_changed(name, NULL, c);
        return LBUS_NAME_PRIMARY_OWNER;
    }
    bconn *owner = conn_by_id(n->queue[0].conn_id);
    if ((flags & LBUS_NAME_REPLACE_EXISTING) && (n->queue[0].flags & LBUS_NAME_ALLOW_REPLACEMENT)) {
        uint32_t old_flags = n->queue[0].flags;
        uint64_t old_id = n->queue[0].conn_id;
        remove_from_queue(n, 0);
        if (queue_insert(n, 0, c->id, flags) < 0)
            return -1;
        c->nnames++;
        // The replaced owner keeps its place in the queue unless it asked not to queue.
        if (owner && !(old_flags & LBUS_NAME_DO_NOT_QUEUE))
            queue_insert(n, 1, old_id, old_flags);
        else if (owner)
            owner->nnames--;
        owner_changed(name, owner, c);
        return LBUS_NAME_PRIMARY_OWNER;
    }
    if (flags & LBUS_NAME_DO_NOT_QUEUE)
        return LBUS_NAME_EXISTS;
    if (queue_insert(n, n->count, c->id, flags) < 0)
        return -1;
    c->nnames++;
    return LBUS_NAME_IN_QUEUE;
}

static int release_name(bconn *c, const char *name)
{
    bname *n = name_find(name);
    if (!n)
        return 2; // NON_EXISTENT
    for (int i = 0; i < n->count; i++) {
        if (n->queue[i].conn_id != c->id)
            continue;
        remove_from_queue(n, i);
        c->nnames--;
        if (i == 0) {
            bconn *next = NULL;
            while (n->count && !(next = conn_by_id(n->queue[0].conn_id)))
                remove_from_queue(n, 0);
            owner_changed(name, c, next);
        }
        name_delete_if_empty(n);
        return 1; // RELEASED
    }
    return 3; // NOT_OWNER
}

void names_drop_conn(bconn *c)
{
    for (bname *n = g_bus.names, *next; n; n = next) {
        next = n->next;
        for (int i = 0; i < n->count; i++) {
            if (n->queue[i].conn_id == c->id) {
                char *name = strdup(n->name);
                if (name) {
                    release_name(c, name);
                    free(name);
                }
                break;
            }
        }
    }
}

/* ---------------- match rules ---------------- */

static const char *const RULE_KEYS[] = { "type", "sender", "path", "path_namespace", "iface", "member", "arg0", NULL };

static bool rule_valid(const lbus_val *r)
{
    if (!r || r->type != LBUS_MAP)
        return false;
    for (uint32_t i = 0; i < r->map.count; i++) {
        bool known = false;
        for (const char *const *k = RULE_KEYS; *k; k++)
            known |= strcmp(*k, r->map.keys[i]) == 0;
        if (!known || r->map.vals[i]->type != LBUS_STRING)
            return false;
    }
    const char *type = lbus_val_str(lbus_map_get(r, "type"), "signal");
    return strcmp(type, "signal") == 0 || strcmp(type, "call") == 0 || strcmp(type, "reply") == 0 ||
           strcmp(type, "error") == 0;
}

static bool str_field_match(const lbus_val *rule, const char *key, const char *value)
{
    const char *want = lbus_val_str(lbus_map_get(rule, key), NULL);
    return !want || (value && strcmp(want, value) == 0);
}

bool rule_matches(const lbus_val *rule, const lbus_msg *m, const bconn *from)
{
    static const char *const types[] = { "", "call", "reply", "error", "signal" };
    if (strcmp(lbus_val_str(lbus_map_get(rule, "type"), "signal"), types[m->type]) != 0)
        return false;
    const char *sender = lbus_val_str(lbus_map_get(rule, "sender"), NULL);
    if (sender) {
        const char *actual = from ? from->unique : LBUS_BUS_NAME;
        const char *want = name_owner_unique(sender);
        if (!want || strcmp(want, actual) != 0)
            return false;
    }
    const char *ns = lbus_val_str(lbus_map_get(rule, "path_namespace"), NULL);
    if (ns && strcmp(ns, "/") != 0) {
        size_t n = strlen(ns);
        if (!m->path || strncmp(m->path, ns, n) != 0 || (m->path[n] != '\0' && m->path[n] != '/'))
            return false;
    }
    const char *arg0 = lbus_val_str(lbus_map_get(rule, "arg0"), NULL);
    if (arg0) {
        const char *a = lbus_msg_body_str(m, 0);
        if (!a || strcmp(a, arg0) != 0)
            return false;
    }
    return str_field_match(rule, "path", m->path) && str_field_match(rule, "iface", m->iface) &&
           str_field_match(rule, "member", m->member);
}

/* ---------------- lumen.Bus methods ---------------- */

static void reply_ok(bconn *c, lbus_msg *m, lbus_val *body)
{
    if (m->flags & LBUS_FLAG_NO_REPLY)
        lbus_val_free(body);
    else
        send_reply(c, m->serial, body);
}

void bus_method(bconn *c, lbus_msg *m)
{
    const char *member = m->member;
    const lbus_val *args = m->body;
    const char *s = NULL;
    uint64_t u = 0;
    const lbus_val *map = NULL;

    if (m->iface && strcmp(m->iface, LBUS_BUS_IFACE) != 0 && strcmp(m->iface, "lumen.Peer") != 0) {
        send_error(c->id, m->serial, LBUS_ERR_UNKNOWN_INTERFACE, "lumen.Bus has no interface %s", m->iface);
        goto out;
    }
    if (strcmp(member, "Hello") == 0) {
        if (c->hello) {
            send_error(c->id, m->serial, LBUS_ERR_FAILED, "Hello was already called");
            goto out;
        }
        c->hello = true;
        reply_ok(c, m, lbus_pack("s", c->unique));
        bus_signal(NULL, "NameOwnerChanged", lbus_pack("sss", c->unique, "", c->unique));
    } else if (strcmp(member, "Ping") == 0) {
        reply_ok(c, m, NULL);
    } else if (strcmp(member, "RequestName") == 0 && lbus_unpack(args, "su", &s, &u) == 0) {
        if (!lbus_valid_well_known_name(s) || strncmp(s, "lumen.Bus", 9) == 0) {
            send_error(c->id, m->serial, LBUS_ERR_INVALID_ARGS, "'%s' cannot be requested", s);
        } else if (!policy_may_own(c, s)) {
            send_error(c->id, m->serial, LBUS_ERR_ACCESS_DENIED, "uid %u may not own %s", (unsigned)c->uid, s);
        } else if (c->nnames >= MAX_NAMES_PER_CONN) {
            send_error(c->id, m->serial, LBUS_ERR_LIMITS_EXCEEDED, "too many names");
        } else {
            int rc = request_name(c, s, (uint32_t)u);
            if (rc < 0)
                send_error(c->id, m->serial, LBUS_ERR_FAILED, "out of memory");
            else
                reply_ok(c, m, lbus_pack("u", (uint64_t)rc));
        }
    } else if (strcmp(member, "ReleaseName") == 0 && lbus_unpack(args, "s", &s) == 0) {
        reply_ok(c, m, lbus_pack("u", (uint64_t)release_name(c, s)));
    } else if (strcmp(member, "ListNames") == 0 && lbus_sig_match(args, "")) {
        lbus_val *list = lbus_array();
        lbus_array_append(list, lbus_string(LBUS_BUS_NAME));
        for (bconn *x = g_bus.conns; x; x = x->next)
            if (!x->dead && x->hello)
                lbus_array_append(list, lbus_string(x->unique));
        for (bname *n = g_bus.names; n; n = n->next)
            if (n->count)
                lbus_array_append(list, lbus_string(n->name));
        reply_ok(c, m, lbus_pack("a", list));
    } else if (strcmp(member, "ListActivatableNames") == 0 && lbus_sig_match(args, "")) {
        lbus_val *list = lbus_array();
        for (service *sv = g_bus.services; sv; sv = sv->next)
            lbus_array_append(list, lbus_string(sv->name));
        reply_ok(c, m, lbus_pack("a", list));
    } else if (strcmp(member, "NameHasOwner") == 0 && lbus_unpack(args, "s", &s) == 0) {
        reply_ok(c, m, lbus_pack("b", name_owner_unique(s) != NULL));
    } else if (strcmp(member, "GetNameOwner") == 0 && lbus_unpack(args, "s", &s) == 0) {
        const char *owner = name_owner_unique(s);
        if (owner)
            reply_ok(c, m, lbus_pack("s", owner));
        else
            send_error(c->id, m->serial, LBUS_ERR_NAME_HAS_NO_OWNER, "%s has no owner", s);
    } else if (strcmp(member, "GetConnectionCredentials") == 0 && lbus_unpack(args, "s", &s) == 0) {
        bconn *t = resolve_dest(s);
        if (strcmp(s, LBUS_BUS_NAME) == 0) {
            lbus_val *cred = lbus_map();
            lbus_map_set(cred, "uid", lbus_uint(getuid()));
            lbus_map_set(cred, "gid", lbus_uint(getgid()));
            lbus_map_set(cred, "pid", lbus_uint((uint64_t)getpid()));
            reply_ok(c, m, lbus_pack("m", cred));
        } else if (!t) {
            send_error(c->id, m->serial, LBUS_ERR_NAME_HAS_NO_OWNER, "%s has no owner", s);
        } else {
            lbus_val *cred = lbus_map();
            lbus_map_set(cred, "uid", lbus_uint(t->uid));
            lbus_map_set(cred, "gid", lbus_uint(t->gid));
            lbus_map_set(cred, "pid", lbus_uint((uint64_t)t->pid));
            reply_ok(c, m, lbus_pack("m", cred));
        }
    } else if (strcmp(member, "AddMatch") == 0 && lbus_unpack(args, "m", &map) == 0) {
        if (!rule_valid(map)) {
            send_error(c->id, m->serial, LBUS_ERR_INVALID_ARGS, "invalid match rule");
        } else if (c->nmatches >= MAX_MATCHES) {
            send_error(c->id, m->serial, LBUS_ERR_LIMITS_EXCEEDED, "too many match rules");
        } else {
            lbus_val **n = realloc(c->matches, (size_t)(c->nmatches + 1) * sizeof(*n));
            lbus_val *copy = lbus_val_dup(map);
            if (!n || !copy) {
                if (n)
                    c->matches = n;
                lbus_val_free(copy);
                send_error(c->id, m->serial, LBUS_ERR_FAILED, "out of memory");
            } else {
                c->matches = n;
                c->matches[c->nmatches++] = copy;
                reply_ok(c, m, NULL);
            }
        }
    } else if (strcmp(member, "RemoveMatch") == 0 && lbus_unpack(args, "m", &map) == 0) {
        int i = 0;
        while (i < c->nmatches && !lbus_val_equal(c->matches[i], map))
            i++;
        if (i == c->nmatches) {
            send_error(c->id, m->serial, LBUS_ERR_INVALID_ARGS, "no such match rule");
        } else {
            lbus_val_free(c->matches[i]);
            memmove(&c->matches[i], &c->matches[i + 1], (size_t)(c->nmatches - i - 1) * sizeof(lbus_val *));
            c->nmatches--;
            reply_ok(c, m, NULL);
        }
    } else if (strcmp(member, "StartServiceByName") == 0 && lbus_unpack(args, "s", &s) == 0) {
        if (name_owner_unique(s)) {
            reply_ok(c, m, lbus_pack("u", (uint64_t)2));
        } else if (!service_find(s)) {
            send_error(c->id, m->serial, LBUS_ERR_SERVICE_UNKNOWN, "no service file provides %s", s);
        } else {
            // A queued message without a member is a start request: answered with STARTED (1) once
            // the service owns the name.
            lbus_msg *req = lbus_msg_new(LBUS_MSG_CALL);
            if (req)
                req->serial = m->serial;
            if (!req || !activation_start(s, req, c->id))
                send_error(c->id, m->serial, LBUS_ERR_ACTIVATION_FAILED, "could not start %s", s);
        }
    } else if (strcmp(member, "BecomeMonitor") == 0 && lbus_sig_match(args, "")) {
        if (g_bus.system && c->uid != 0) {
            send_error(c->id, m->serial, LBUS_ERR_ACCESS_DENIED, "only root may monitor the system bus");
        } else {
            reply_ok(c, m, NULL);
            names_drop_conn(c);
            c->monitor = true;
        }
    } else if (!c->hello) {
        conn_kill(c, "first message was not Hello");
    } else {
        send_error(c->id, m->serial, LBUS_ERR_UNKNOWN_METHOD, "lumen.Bus has no method %s with these arguments",
                   member);
    }
out:
    lbus_msg_free(m);
}
