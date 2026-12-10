/**********************************************
*  Filename: history.c
*  Description: growing list of chat messages kept in dynamic memory
*  Author: Konrad Swierczek
*  Assignment: CPE-2600 Lab 15 - Final Project (mqchat)
*  Section: 111
***********************************************/
#define _POSIX_C_SOURCE 200809L

#include <stdlib.h>
#include <string.h>

#include "history.h"

#define INITIAL_CAPACITY 16

void history_init(history_t *h)
{
    h->items = NULL;
    h->count = 0;
    h->capacity = 0;
}

int history_add(history_t *h, const char *from, const char *text, int urgent)
{
    // Grow the array (double it) when it is full
    if (h->count == h->capacity) {
        size_t new_capacity = h->capacity ? h->capacity * 2 : INITIAL_CAPACITY;
        entry_t *bigger = realloc(h->items, new_capacity * sizeof(entry_t));
        if (bigger == NULL) {
            return -1;                 // old array is still valid and still owned
        }
        h->items = bigger;
        h->capacity = new_capacity;
    }

    // Keep our own copies of the strings
    char *from_copy = strdup(from);
    char *text_copy = strdup(text);
    if (from_copy == NULL || text_copy == NULL) {
        free(from_copy);
        free(text_copy);
        return -1;
    }

    entry_t *e = &h->items[h->count++];
    e->when = time(NULL);
    e->from = from_copy;
    e->text = text_copy;
    e->urgent = urgent;
    return 0;
}

void history_free(history_t *h)
{
    for (size_t i = 0; i < h->count; i++) {
        free(h->items[i].from);
        free(h->items[i].text);
    }
    free(h->items);
    history_init(h);
}
