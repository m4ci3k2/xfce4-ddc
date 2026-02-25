/* -*- c-basic-offset: 2 -*- vi:set ts=2 sts=2 sw=2:
 * * Copyright (C) 2014 Eric Koegel <eric@xfce.org>
 *
 * Licensed under the GNU General Public License Version 2
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301 USA
 */
/*
 * Based on the scale menu item implementation of the indicator applet:
 * Authors:
 *    Cody Russell <crussell@canonical.com>
 * http://bazaar.launchpad.net/~indicator-applet-developers/ido/trunk.14.10/view/head:/src/idoscalemenuitem.h
 */

#include "ddc-scalemenuitem.h"

#include <gdk/gdk.h>
#include <gdk/gdkkeysyms.h>

/* for DBG/TRACE */
#include <libxfce4util/libxfce4util.h>

struct _DdcScaleMenuItem {
  GtkImageMenuItem parent_instance;

  GtkWidget *scale;
  GtkWidget *image;
  GtkWidget *vbox;
  GtkWidget *hbox;

  gboolean ignore_value_changed;
  gboolean grabbed;
};

enum { SLIDER_GRABBED, SLIDER_RELEASED, VALUE_CHANGED, LAST_SIGNAL };

static guint signals[LAST_SIGNAL] = {0};

static void ddc_scale_menu_item_scale_value_changed(GtkRange *range,
                                                    gpointer user_data) {
  DdcScaleMenuItem *self = DDC_SCALE_MENU_ITEM(user_data);
  gdouble value = gtk_range_get_value(range);

  if (!self->ignore_value_changed)
    g_signal_emit(self, signals[VALUE_CHANGED], 0, value);
}

static gboolean ddc_scale_menu_item_button_press_event(GtkWidget *item,
                                                       GdkEventButton *event) {
  DdcScaleMenuItem *self;
  GtkAllocation alloc;
  gint x, y;

  g_return_val_if_fail(DDC_IS_SCALE_MENU_ITEM(item), FALSE);

  if ((event->type == GDK_2BUTTON_PRESS) || (event->type == GDK_3BUTTON_PRESS))
    return TRUE;

  self = DDC_SCALE_MENU_ITEM(item);

  gtk_widget_get_allocation(self->scale, &alloc);
  gtk_widget_translate_coordinates(item, self->scale, event->x, event->y, &x,
                                   &y);
  if (x > 0 && x < alloc.width && y > 0 && y < alloc.height) {
    gtk_widget_event(self->scale, (GdkEvent *)event);
  }

  if (!self->grabbed) {
    self->grabbed = TRUE;
    g_signal_emit(item, signals[SLIDER_GRABBED], 0);
  }

  return TRUE;
}

static gboolean
ddc_scale_menu_item_button_release_event(GtkWidget *item,
                                         GdkEventButton *event) {
  DdcScaleMenuItem *self;
  GtkAllocation alloc;
  gint x, y;

  g_return_val_if_fail(DDC_IS_SCALE_MENU_ITEM(item), FALSE);

  self = (DDC_SCALE_MENU_ITEM(item));

  gtk_widget_get_allocation(self->scale, &alloc);
  gtk_widget_translate_coordinates(item, self->scale, event->x, event->y, &x,
                                   &y);
  if (x > 0 && x < alloc.width && y > 0 && y < alloc.height) {
    gtk_widget_event(self->scale, (GdkEvent *)event);
  }

  if (self->grabbed) {
    self->grabbed = FALSE;
    g_signal_emit(item, signals[SLIDER_RELEASED], 0);
  }

  return TRUE;
}

static gboolean ddc_scale_menu_item_motion_notify_event(GtkWidget *item,
                                                        GdkEventMotion *event) {
  DdcScaleMenuItem *self;
  GtkWidget *scale;
  GtkAllocation alloc;
  gint x, y;

  g_return_val_if_fail(DDC_IS_SCALE_MENU_ITEM(item), FALSE);

  self = DDC_SCALE_MENU_ITEM(item);
  scale = self->scale;

  gtk_widget_get_allocation(self->scale, &alloc);
  gtk_widget_translate_coordinates(item, self->scale, event->x, event->y, &x,
                                   &y);

  if (x > 0 && x < alloc.width && y > 0 && y < alloc.height) {
    gtk_widget_event(scale, (GdkEvent *)event);
  }

  return TRUE;
}

static gboolean ddc_scale_menu_item_scroll_event(GtkWidget *item,
                                                 GdkEventScroll *event) {
  DdcScaleMenuItem *self;
  GtkWidget *scale;

  g_return_val_if_fail(DDC_IS_SCALE_MENU_ITEM(item), FALSE);

  self = DDC_SCALE_MENU_ITEM(item);
  scale = self->scale;

  gtk_widget_event(scale, (GdkEvent *)event);

  return TRUE;
}

static void ddc_scale_menu_hidden(GtkWidget *menu, DdcScaleMenuItem *scale) {
  g_return_if_fail(DDC_IS_SCALE_MENU_ITEM(scale));
  g_return_if_fail(GTK_IS_MENU(menu));

  if (scale->grabbed) {
    scale->grabbed = FALSE;
    g_signal_emit(scale, signals[SLIDER_RELEASED], 0);
  }
}

static void ddc_scale_menu_item_parent_set(GtkWidget *item,
                                           GtkWidget *previous_parent)

{
  GtkWidget *parent;

  g_return_if_fail(DDC_IS_SCALE_MENU_ITEM(item));

  if (previous_parent != NULL) {
    g_signal_handlers_disconnect_by_func(previous_parent, ddc_scale_menu_hidden,
                                         item);
  }

  parent = gtk_widget_get_parent(item);

  if (parent != NULL) {
    g_signal_connect(parent, "hide", G_CALLBACK(ddc_scale_menu_hidden), item);
  }
}

G_GNUC_BEGIN_IGNORE_DEPRECATIONS
G_DEFINE_TYPE_WITH_CODE(DdcScaleMenuItem, ddc_scale_menu_item,
                        GTK_TYPE_IMAGE_MENU_ITEM,
                        g_type_add_class_private(g_define_type_id, 0))
G_GNUC_END_IGNORE_DEPRECATIONS

static void ddc_scale_menu_item_class_init(DdcScaleMenuItemClass *klass) {
  GtkWidgetClass *widget_class = GTK_WIDGET_CLASS(klass);

  widget_class->button_press_event = ddc_scale_menu_item_button_press_event;
  widget_class->button_release_event = ddc_scale_menu_item_button_release_event;
  widget_class->motion_notify_event = ddc_scale_menu_item_motion_notify_event;
  widget_class->scroll_event = ddc_scale_menu_item_scroll_event;
  widget_class->parent_set = ddc_scale_menu_item_parent_set;

  signals[SLIDER_GRABBED] = g_signal_new(
      "slider-grabbed", G_OBJECT_CLASS_TYPE(klass), G_SIGNAL_RUN_FIRST, 0, NULL,
      NULL, g_cclosure_marshal_VOID__VOID, G_TYPE_NONE, 0);

  signals[SLIDER_RELEASED] = g_signal_new(
      "slider-released", G_OBJECT_CLASS_TYPE(klass), G_SIGNAL_RUN_FIRST, 0,
      NULL, NULL, g_cclosure_marshal_VOID__VOID, G_TYPE_NONE, 0);

  signals[VALUE_CHANGED] = g_signal_new(
      "value-changed", G_OBJECT_CLASS_TYPE(klass), G_SIGNAL_RUN_FIRST, 0, NULL,
      NULL, g_cclosure_marshal_VOID__DOUBLE, G_TYPE_NONE, 1, G_TYPE_DOUBLE);
}

static void ddc_scale_menu_item_init(DdcScaleMenuItem *self) {
  self->scale = NULL;
  self->image = NULL;
  self->hbox = NULL;
  self->vbox = NULL;
  self->grabbed = FALSE;
  self->ignore_value_changed = FALSE;
}

GtkWidget *ddc_scale_menu_item_get_scale(DdcScaleMenuItem *item) {
  g_return_val_if_fail(DDC_IS_SCALE_MENU_ITEM(item), NULL);
  return item->scale;
}

/* Public API */
GtkWidget *ddc_scale_menu_item_new_with_range(gdouble min, gdouble max,
                                              gdouble step, gdouble base) {
  DdcScaleMenuItem *scale_item =
      DDC_SCALE_MENU_ITEM(g_object_new(DDC_TYPE_SCALE_MENU_ITEM, NULL));

  /* Configure the menu item image */
  scale_item->image = gtk_image_new_from_icon_name(
      "display-brightness-symbolic", GTK_ICON_SIZE_MENU);
  G_GNUC_BEGIN_IGNORE_DEPRECATIONS
  gtk_image_menu_item_set_image(GTK_IMAGE_MENU_ITEM(scale_item),
                                scale_item->image);
  G_GNUC_END_IGNORE_DEPRECATIONS

  /* Configure the menu item scale */
  scale_item->scale =
      gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, min, max, step);
  gtk_widget_set_size_request(scale_item->scale, 100, -1);
  gtk_range_set_inverted(GTK_RANGE(scale_item->scale), FALSE);
  gtk_scale_set_draw_value(GTK_SCALE(scale_item->scale), FALSE);
  gtk_range_set_round_digits(GTK_RANGE(scale_item->scale), 0);

  if (base > 0.0 && base < max)
    gtk_scale_add_mark(GTK_SCALE(scale_item->scale), base, GTK_POS_BOTTOM,
                       NULL);

  if (max > 100.0)
    gtk_scale_add_mark(GTK_SCALE(scale_item->scale), 100.0, GTK_POS_BOTTOM,
                       NULL);

  /* Pack the scale widget */
  scale_item->hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  scale_item->vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_box_pack_start(GTK_BOX(scale_item->hbox), scale_item->scale, TRUE, TRUE,
                     0);
  gtk_container_add(GTK_CONTAINER(scale_item), scale_item->hbox);
  gtk_widget_show_all(scale_item->hbox);

  /* Connect events */
  g_signal_connect(scale_item->scale, "value-changed",
                   G_CALLBACK(ddc_scale_menu_item_scale_value_changed),
                   scale_item);
  gtk_widget_add_events(GTK_WIDGET(scale_item), GDK_SCROLL_MASK |
                                                    GDK_POINTER_MOTION_MASK |
                                                    GDK_BUTTON_MOTION_MASK);

  /* Keep references to the widgets */
  g_object_ref(scale_item->scale);
  g_object_ref(scale_item->hbox);
  g_object_ref(scale_item->vbox);

  return GTK_WIDGET(scale_item);
}

void ddc_scale_menu_item_set_range(DdcScaleMenuItem *item, gdouble min,
                                   gdouble max) {
  g_return_if_fail(DDC_IS_SCALE_MENU_ITEM(item));

  GtkWidget *scale = ddc_scale_menu_item_get_scale(item);
  gtk_range_set_range(GTK_RANGE(scale), min, max);
}

gdouble ddc_scale_menu_item_get_value(DdcScaleMenuItem *item) {
  g_return_val_if_fail(DDC_IS_SCALE_MENU_ITEM(item), 0.0);

  return gtk_range_get_value(GTK_RANGE(item->scale));
}

void ddc_scale_menu_item_set_value(DdcScaleMenuItem *item, gdouble value) {
  g_return_if_fail(DDC_IS_SCALE_MENU_ITEM(item));

  gtk_range_set_value(GTK_RANGE(item->scale), value);
}
