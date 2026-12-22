// The Photos app: the slideshow (photo_show.h), and the list of the photos with what can be done with each.
#pragma once
#include "lvgl.h"

void photos_open(int first);     // the app to the front with the slideshow, from photo `first` (-1: go on); the list when there are none
void photos_focus(int first);    // the same from outside (an assistant): the screen wakes; a message on it stays
void photos_list_open(void);
void photos_quick_settings(lv_obj_t *parent);   // the panel over the slideshow: a few rows of Settings > Photos
