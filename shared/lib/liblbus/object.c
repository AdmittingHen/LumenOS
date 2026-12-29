// SPDX-License-Identifier: MIT
// liblbus exported objects: method dispatch with signature checks, replies, and the standard
// lumen.Introspectable / lumen.Properties / lumen.Peer interfaces (docs/lbus.md §8).
#define _GNU_SOURCE
#include "conn_internal.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IFACE_INTROSPECT "lumen.Introspectable"
#define IFACE_PROPS      "lumen.Properties"
#define IFACE_PEER       "lumen.Peer"

int lbus_export(lbus_conn *c, const char *path, const lbus_iface_desc *iface, void *userdata)
{
    if (!lbus_valid_path(path) || !iface || !lbus_valid_interface(iface->name))
        return -EINVAL;
    for (export_entry *e = c->exports; e; e = e->next)
        if (strcmp(e->path, path) == 0 && strcmp(e->iface->name, iface->name) == 0)
            return -EEXIST;
    export_entry *e = calloc(1, sizeof(*e));
    if (!e || !(e->path = strdup(path))) {
        free(e);
        return -ENOMEM;
    }
    e->iface = iface;
    e->userdata = userdata;
    e->next = c->exports;
    c->exports = e;
    return 0;
}

int lbus_unexport(lbus_conn *c, const char *path, const char *iface)
{
    for (export_entry **pp = &c->exports; *pp; pp = &(*pp)->next) {
        export_entry *e = *pp;
        if (strcmp(e->path, path) == 0 && strcmp(e->iface->name, iface) == 0) {
            *pp = e->next;
            free(e->path);
            free(e);
            return 0;
        }
    }
    return -ENOENT;
}

const lbus_msg *lbus_ctx_msg(const lbus_call_ctx *ctx) { return ctx->msg; }
lbus_conn *lbus_ctx_conn(const lbus_call_ctx *ctx) { return ctx->conn; }

static void ctx_free(lbus_call_ctx *ctx)
{
    lbus_msg_free(ctx->msg);
    free(ctx);
}

static int send_reply(lbus_call_ctx *ctx, lbus_msg *r)
{
    int rc = 0;
    if (!(ctx->msg->flags & LBUS_FLAG_NO_REPLY) && ctx->msg->sender) {
        r->reply_serial = ctx->msg->serial;
        lbus_msg_set(&r->dest, ctx->msg->sender);
        rc = lbus_conn_send(ctx->conn, r);
    }
    lbus_msg_free(r);
    ctx_free(ctx);
    return rc;
}

static int vreply_error(lbus_call_ctx *ctx, const char *name, const char *fmt, va_list ap)
{
    char text[512];
    vsnprintf(text, sizeof(text), fmt, ap);
    lbus_msg *r = lbus_msg_new(LBUS_MSG_ERROR);
    if (!r) {
        ctx_free(ctx);
        return -ENOMEM;
    }
    lbus_msg_set(&r->error, name);
    lbus_array_append(r->body, lbus_string(text));
    return send_reply(ctx, r);
}

int lbus_reply_error(lbus_call_ctx *ctx, const char *name, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int rc = vreply_error(ctx, name, fmt, ap);
    va_end(ap);
    return rc;
}

int lbus_reply(lbus_call_ctx *ctx, lbus_val *results)
{
    if (ctx->out_sig && !lbus_sig_match(results, ctx->out_sig)) {
        lbus_val_free(results);
        return lbus_reply_error(ctx, LBUS_ERR_FAILED, "internal error: %s returned values that do not match "
                                "its signature '%s'", ctx->msg->member, ctx->out_sig);
    }
    lbus_msg *r = lbus_msg_new(LBUS_MSG_REPLY);
    if (!r) {
        lbus_val_free(results);
        ctx_free(ctx);
        return -ENOMEM;
    }
    if (results) {
        lbus_val_free(r->body);
        r->body = results;
    }
    return send_reply(ctx, r);
}

/* ---------------- standard interfaces ---------------- */

static lbus_val *describe_iface(const lbus_iface_desc *d)
{
    lbus_val *iface = lbus_map(), *methods = lbus_map(), *signals = lbus_map(), *props = lbus_map();
    for (const lbus_method_desc *m = d->methods; m && m->name; m++) {
        lbus_val *mm = lbus_map();
        lbus_map_set(mm, "in", lbus_string(m->in_sig));
        lbus_map_set(mm, "out", lbus_string(m->out_sig));
        lbus_map_set(methods, m->name, mm);
    }
    for (const lbus_signal_desc *s = d->signals; s && s->name; s++)
        lbus_map_set(signals, s->name, lbus_string(s->sig));
    for (const lbus_prop_desc *p = d->props; p && p->name; p++) {
        lbus_val *pm = lbus_map();
        lbus_map_set(pm, "sig", lbus_string(p->sig));
        lbus_map_set(pm, "access", lbus_string(p->set ? "readwrite" : "read"));
        lbus_map_set(props, p->name, pm);
    }
    lbus_map_set(iface, "methods", methods);
    lbus_map_set(iface, "signals", signals);
    lbus_map_set(iface, "properties", props);
    return iface;
}

static export_entry *find_export(lbus_conn *c, const char *path, const char *iface)
{
    for (export_entry *e = c->exports; e; e = e->next)
        if (strcmp(e->path, path) == 0 && (!iface || strcmp(e->iface->name, iface) == 0))
            return e;
    return NULL;
}

static const lbus_prop_desc *find_prop(const export_entry *e, const char *name)
{
    for (const lbus_prop_desc *p = e->iface->props; p && p->name; p++)
        if (strcmp(p->name, name) == 0)
            return p;
    return NULL;
}

static lbus_val *prop_value(const export_entry *e, const lbus_prop_desc *p)
{
    lbus_val *v = p->get ? p->get(e->userdata) : NULL;
    if (v && p->sig[0] != 'v' && (char)v->type != p->sig[0]) {
        lbus_val_free(v);
        v = NULL;
    }
    return v;
}

static void handle_builtin(lbus_conn *c, lbus_call_ctx *ctx, const char *path)
{
    lbus_msg *m = ctx->msg;
    if (strcmp(m->iface, IFACE_PEER) == 0 && strcmp(m->member, "Ping") == 0) {
        lbus_reply(ctx, NULL);
        return;
    }
    if (strcmp(m->iface, IFACE_INTROSPECT) == 0 && strcmp(m->member, "Introspect") == 0) {
        lbus_val *all = lbus_map();
        for (export_entry *e = c->exports; e; e = e->next)
            if (strcmp(e->path, path) == 0)
                lbus_map_set(all, e->iface->name, describe_iface(e->iface));
        lbus_reply(ctx, lbus_pack("m", all));
        return;
    }
    if (strcmp(m->iface, IFACE_PROPS) == 0) {
        const char *iface = NULL, *name = NULL;
        const lbus_val *value = NULL;
        if (strcmp(m->member, "GetAll") == 0 && lbus_unpack(m->body, "s", &iface) == 0) {
            export_entry *e = find_export(c, path, iface);
            if (!e) {
                lbus_reply_error(ctx, LBUS_ERR_UNKNOWN_INTERFACE, "no interface %s at %s", iface, path);
                return;
            }
            lbus_val *all = lbus_map();
            for (const lbus_prop_desc *p = e->iface->props; p && p->name; p++) {
                lbus_val *v = prop_value(e, p);
                if (v)
                    lbus_map_set(all, p->name, v);
            }
            lbus_reply(ctx, lbus_pack("m", all));
            return;
        }
        bool is_get = strcmp(m->member, "Get") == 0 && lbus_unpack(m->body, "ss", &iface, &name) == 0;
        bool is_set = strcmp(m->member, "Set") == 0 && lbus_unpack(m->body, "ssv", &iface, &name, &value) == 0;
        if (is_get || is_set) {
            export_entry *e = find_export(c, path, iface);
            const lbus_prop_desc *p = e ? find_prop(e, name) : NULL;
            if (!p) {
                lbus_reply_error(ctx, LBUS_ERR_UNKNOWN_PROPERTY, "no property %s.%s at %s", iface, name, path);
                return;
            }
            if (is_get) {
                lbus_val *v = prop_value(e, p);
                if (!v)
                    lbus_reply_error(ctx, LBUS_ERR_FAILED, "property %s is not available", name);
                else
                    lbus_reply(ctx, lbus_pack("v", v));
                return;
            }
            if (!p->set) {
                lbus_reply_error(ctx, LBUS_ERR_PROPERTY_READ_ONLY, "property %s is read-only", name);
                return;
            }
            if (p->sig[0] != 'v' && (char)value->type != p->sig[0]) {
                lbus_reply_error(ctx, LBUS_ERR_INVALID_ARGS, "property %s has type '%s'", name, p->sig);
                return;
            }
            int rc = p->set(value, e->userdata);
            if (rc < 0) {
                lbus_reply_error(ctx, rc == -EACCES || rc == -EPERM ? LBUS_ERR_ACCESS_DENIED : LBUS_ERR_FAILED,
                                 "setting %s failed: %s", name, strerror(-rc));
                return;
            }
            const char *names[] = { name, NULL };
            lbus_properties_changed(c, path, iface, names);
            lbus_reply(ctx, NULL);
            return;
        }
    }
    lbus_reply_error(ctx, LBUS_ERR_UNKNOWN_METHOD, "no method %s.%s at %s", m->iface, m->member, path);
}

void lbus_object_handle_call(lbus_conn *c, lbus_msg *m)
{
    lbus_call_ctx *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) {
        lbus_msg_free(m);
        return;
    }
    ctx->conn = c;
    ctx->msg = m;

    bool path_known = find_export(c, m->path, NULL) != NULL;
    if (m->iface && (strcmp(m->iface, IFACE_PEER) == 0 ||
                     (path_known && (strcmp(m->iface, IFACE_INTROSPECT) == 0 || strcmp(m->iface, IFACE_PROPS) == 0)))) {
        handle_builtin(c, ctx, m->path);
        return;
    }
    if (!path_known) {
        lbus_reply_error(ctx, LBUS_ERR_UNKNOWN_OBJECT, "no object at %s", m->path);
        return;
    }
    for (export_entry *e = c->exports; e; e = e->next) {
        if (strcmp(e->path, m->path) != 0 || (m->iface && strcmp(e->iface->name, m->iface) != 0))
            continue;
        for (const lbus_method_desc *md = e->iface->methods; md && md->name; md++) {
            if (strcmp(md->name, m->member) != 0)
                continue;
            if (!lbus_sig_match(m->body, md->in_sig)) {
                lbus_reply_error(ctx, LBUS_ERR_INVALID_ARGS, "%s.%s expects arguments '%s'", e->iface->name,
                                 md->name, md->in_sig);
                return;
            }
            ctx->out_sig = md->out_sig;
            md->fn(ctx, m->body, e->userdata);
            return;
        }
    }
    if (m->iface && !find_export(c, m->path, m->iface))
        lbus_reply_error(ctx, LBUS_ERR_UNKNOWN_INTERFACE, "no interface %s at %s", m->iface, m->path);
    else
        lbus_reply_error(ctx, LBUS_ERR_UNKNOWN_METHOD, "no method %s at %s", m->member, m->path);
}

int lbus_properties_changed(lbus_conn *c, const char *path, const char *iface, const char *const *names)
{
    export_entry *e = find_export(c, path, iface);
    if (!e)
        return -ENOENT;
    lbus_val *changed = lbus_map();
    if (!changed)
        return -ENOMEM;
    for (; names && *names; names++) {
        const lbus_prop_desc *p = find_prop(e, *names);
        lbus_val *v = p ? prop_value(e, p) : NULL;
        if (v)
            lbus_map_set(changed, *names, v);
    }
    return lbus_emit(c, NULL, path, IFACE_PROPS, "PropertiesChanged", lbus_pack("sm", iface, changed));
}
