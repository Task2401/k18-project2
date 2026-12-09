#ifndef ISAM_H
#define ISAM_H

#include "bf.h"

/* Σταθερές */
#define ISAM_BUFFERS_FOR_SORTING 50   /* max pinned blocks στο SortAscending */
#define ISAM_MAGIC        "ISAMIDX"
#define ISAM_MAX_KEY      32          /* μεγαλύτερο attrLen = 25 */

#define ISAM_KEY_INT      0
#define ISAM_KEY_STRING   1

/* operation για ISAM_GetNextEntry */
#define ISAM_OP_EQUAL     1
#define ISAM_OP_LESS      2
#define ISAM_OP_GREATER   3

/* Κωδικοί λάθους */
typedef enum ISAM_ErrorCode { ISAM_OK, ISAM_ERROR, ISAM_EOVAL, ISAM_EOF } ISAM_ErrorCode;

/*
 * Διάταξη αρχείου .isam (blocks των BF_BLOCK_SIZE bytes):
 *   block 0                 : ISAM_info (μεταδεδομένα, μένει pinned όσο είναι ανοιχτό)
 *   blocks l1First..        : 1ο επίπεδο, l1Count blocks, entries (κλειδί, blockID του heap)
 *   blocks l2First..        : 2ο επίπεδο, l2Count blocks, entries
 *                             (πρώτο κλειδί του block του 1ου επιπέδου, αριθμός block)
 *                             γράφεται μόνο από την ISAM_SortAscending
 * Κάθε block entries: int count (στην αρχή) και μετά count entries των entrySize bytes:
 *   entry = κλειδί (attrLen bytes) + int blockID
 */
#define ISAM_BLOCK_HEADER  ((int)sizeof(int))

typedef struct {
    char magic[8];        /* ISAM_MAGIC, για έλεγχο ότι είναι αρχείο ISAM */
    int  attrType;        /* ISAM_KEY_INT ή ISAM_KEY_STRING */
    int  attrLen;         /* μήκος κλειδιού σε bytes */
    int  entrySize;       /* attrLen + sizeof(int) */
    int  entriesPerBlock; /* (BF_BLOCK_SIZE - ISAM_BLOCK_HEADER) / entrySize */
    int  numEntries;      /* συνολικά entries του 1ου επιπέδου */
    int  sorted;          /* 0 = αταξινόμητο, 1 = ταξινομημένο */
    int  l1First;         /* πρώτο block του 1ου επιπέδου (αρχικά 1) */
    int  l1Count;         /* πλήθος blocks 1ου επιπέδου (αρχικά 0) */
    int  l2First;         /* πρώτο block του 2ου επιπέδου (0 = δεν υπάρχει) */
    int  l2Count;         /* πλήθος blocks 2ου επιπέδου */
} ISAM_info;

/* Κατάσταση iterator της ISAM_GetNextEntry (ένας ανά ανοιχτό αρχείο) */
typedef struct {
    int  active;                  /* 1 αν υπάρχει σάρωση σε εξέλιξη */
    int  op;                      /* operation της τρέχουσας σάρωσης */
    char value[ISAM_MAX_KEY];     /* value της τρέχουσας σάρωσης */
    int  block;                   /* τρέχον block (αριθμός στο αρχείο .isam) */
    int  slot;                    /* επόμενο entry μέσα στο block */
} ISAM_Iterator;

/* Πίνακας ανοιχτών αρχείων .isam (δείκτης = descriptor του BF) */
typedef struct {
    int           used;
    char          name[256];
    BF_Block     *metaBlock;      /* pinned μέχρι το ISAM_CloseIndexFile */
    ISAM_info    *info;          /* δείχνει μέσα στο metaBlock */
    ISAM_Iterator iter;
} ISAM_OpenFile;

extern ISAM_OpenFile ISAM_openFiles[BF_MAX_OPEN_FILES];

/* ---- Μετρητής I/O ("Total I/Os") ---- */
extern long ISAM_ioCount;
BF_ErrorCode ISAM_GetBlock(int fd, int blockNum, BF_Block *block);      /* BF_GetBlock + μέτρηση */
BF_ErrorCode ISAM_AllocateBlock(int fd, BF_Block *block);               /* BF_AllocateBlock + μέτρηση */

/* ---- Βοηθητικές ---- */
int  ISAM_KeyCompare(const ISAM_info *info, const void *a, const void *b);

/* API */
ISAM_ErrorCode ISAM_CreateIndex(const char *fileName, const char *attrName, const int attrLen);
ISAM_ErrorCode ISAM_DestroyIndex(const char *IndexFileName);
ISAM_ErrorCode ISAM_OpenIndexFile(const char *IndexFileName, int *IndexFileDesc);
ISAM_ErrorCode ISAM_CloseIndexFile(int IndexFileDesc);
ISAM_ErrorCode ISAM_InsertEntry(int IndexFileDesc, void *entryValue, void *entryBlockID);
ISAM_ErrorCode ISAM_SortAscending(int IndexFileDesc);
ISAM_ErrorCode ISAM_GetNextEntry(int IndexFileDesc, void *value, int operation, int *retBlockID);
void           ISAM_PrintError(char *ErrorString);
void           ISAM_Close(void);

#endif
