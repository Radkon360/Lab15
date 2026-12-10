/**********************************************
*  Filename: history.h
*  Description: growing list of chat messages kept in dynamic memory
*  Author: Konrad Swierczek
*  Assignment: CPE-2600 Lab 15 - Final Project (mqchat)
*  Section: 111
***********************************************/
#ifndef HISTORY_H
#define HISTORY_H

#include <stddef.h>
#include <time.h>

// One message in the conversation. The strings are copies owned by the list.
typedef struct {
    time_t when;     // when the message was sent or received
    char *from;      // name of the sender
    char *text;      // the message text
    int urgent;      // 1 if it was sent with high priority
} entry_t;

// A list that grows as messages are added (a dynamic array)
typedef struct {
    entry_t *items;
    size_t count;      // messages stored
    size_t capacity;   // slots allocated
} history_t;

// Start an empty history
void history_init(history_t *h);

// Add a message (copies the strings, grows the array when it is full).
// Returns 0 on success and -1 if memory could not be allocated.
int history_add(history_t *h, const char *from, const char *text, int urgent);

// Free everything the history owns and reset it to empty
void history_free(history_t *h);

#endif /* HISTORY_H */
