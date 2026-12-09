#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "isam.h"

ISAM_OpenFile ISAM_openFiles[BF_MAX_OPEN_FILES];
long ISAM_ioCount = 0;
static const char *lastError = "no error";

#define FAIL(msg) do { lastError = (msg); return ISAM_ERROR; } while (0)

/* Μετρητής I/O: κάθε GetBlock/AllocateBlock μετράει 1 */
BF_ErrorCode ISAM_GetBlock(int fd, int blockNum, BF_Block *block) {
  BF_ErrorCode r = BF_GetBlock(fd, blockNum, block);
  if (r == BF_OK) ISAM_ioCount++;
  return r;
}

BF_ErrorCode ISAM_AllocateBlock(int fd, BF_Block *block) {
  BF_ErrorCode r = BF_AllocateBlock(fd, block);
  if (r == BF_OK) ISAM_ioCount++;
  return r;
}

/* Σύγκριση δύο κλειδιών: <0, 0, >0 */
int ISAM_KeyCompare(const ISAM_info *info, const void *a, const void *b) {
    if (info->attrType == ISAM_KEY_INT) {
        int x, y;
        memcpy(&x, a, sizeof(int));
        memcpy(&y, b, sizeof(int));
        return (x > y) - (x < y);
    }
    return strncmp((const char *)a, (const char *)b, info->attrLen);
}

/* Επιστρέφει 1 αν το attrName/attrLen είναι έγκυρο και βάζει τον τύπο του κλειδιού */
static int attr_info(const char *name, int len, int *type) {
    if (!strcmp(name, "id") && len == 4) { *type = ISAM_KEY_INT; return 1;}
    if (!strcmp(name, "firstname") && len == 25) { *type = ISAM_KEY_STRING; return 1;}
    if (!strcmp(name, "lastname") && len == 20) { *type = ISAM_KEY_STRING; return 1;}
    if (!strcmp(name, "postcode") && len == 4) { *type = ISAM_KEY_INT; return 1;}
    if (!strcmp(name, "city") && len == 20) { *type = ISAM_KEY_STRING; return 1;}
    return 0;
}

ISAM_ErrorCode ISAM_CreateIndex(const char *fileName, const char *attrName, const int attrLen) {
    char indexName[256];
    int type, fd;
    BF_Block *block;

    if (fileName == NULL || attrName == NULL) FAIL("CreateIndex: NULL argument");
    if (!attr_info(attrName, attrLen, &type)) FAIL("CreateIndex: unknown attribute or wrong attrLen");
    if (snprintf(indexName, sizeof(indexName), "%s-%s.isam", fileName, attrName) >= (int)sizeof(indexName)) FAIL("CreateIndex: file name too long");
    if (access(indexName, F_OK) == 0) FAIL("CreateIndex: index file already exists");
    if (BF_CreateFile(indexName) != BF_OK) FAIL("CreateIndex: BF_CreateFile failed");
    if (BF_OpenFile(indexName, &fd) != BF_OK) FAIL("CreateIndex: BF_OpenFile failed");

    BF_Block_Init(&block);
    if (ISAM_AllocateBlock(fd, block) != BF_OK) {
        BF_Block_Destroy(&block);
        BF_CloseFile(fd);
        FAIL("CreateIndex: cannot allocate meta block");
  }

    ISAM_info *info = (ISAM_info *)BF_Block_GetData(block);
    memset(info, 0, BF_BLOCK_SIZE);
    strcpy(info->magic, ISAM_MAGIC);
    info->attrType = type;
    info->attrLen = attrLen;
    info->entrySize = attrLen + (int)sizeof(int);
    info->entriesPerBlock = (BF_BLOCK_SIZE - ISAM_BLOCK_HEADER) / info->entrySize;
    info->numEntries = 0;
    info->sorted = 0;
    info->l1First = 1;
    info->l1Count = 0;
    info->l2First = 0;
    info->l2Count = 0;

    BF_Block_SetDirty(block);
    BF_UnpinBlock(block);
    BF_Block_Destroy(&block);

    if (BF_CloseFile(fd) != BF_OK) FAIL("CreateIndex: BF_CloseFile failed");
  return ISAM_OK;
}


ISAM_ErrorCode ISAM_DestroyIndex(const char *IndexFileName) {
    if (IndexFileName == NULL) FAIL("DestroyIndex: NULL argument");
    for (int i = 0; i < BF_MAX_OPEN_FILES; i++)
        if (ISAM_openFiles[i].used && strcmp(ISAM_openFiles[i].name, IndexFileName) == 0)
        FAIL("DestroyIndex: file is open");
    if (remove(IndexFileName) != 0) FAIL("DestroyIndex: cannot remove file");
    return ISAM_OK;
}

ISAM_ErrorCode ISAM_OpenIndexFile(const char *IndexFileName, int *IndexFileDesc) {
  int fd;
  BF_Block *block;
  if (IndexFileName == NULL || IndexFileDesc == NULL) FAIL("OpenIndexFile: NULL argument");
  if (strlen(IndexFileName) >= sizeof(ISAM_openFiles[0].name)) FAIL("OpenIndexFile: name too long");
  if (BF_OpenFile(IndexFileName, &fd) != BF_OK) FAIL("OpenIndexFile: BF_OpenFile failed");
  if (fd < 0 || fd >= BF_MAX_OPEN_FILES || ISAM_openFiles[fd].used) {
    BF_CloseFile(fd);
    FAIL("OpenIndexFile: bad descriptor");
  }

  BF_Block_Init(&block);
  if (ISAM_GetBlock(fd, 0, block) != BF_OK) {
    BF_Block_Destroy(&block);
    BF_CloseFile(fd);
    FAIL("OpenIndexFile: cannot read meta block");
  }

  ISAM_info *info = (ISAM_info *)BF_Block_GetData(block);
  if (strncmp(info->magic, ISAM_MAGIC, sizeof(info->magic)) != 0 ||
      info->attrLen <= 0 || info->attrLen > ISAM_MAX_KEY ||
      info->entrySize != info->attrLen + (int)sizeof(int)) {
    BF_UnpinBlock(block);
    BF_Block_Destroy(&block);
    BF_CloseFile(fd);
    FAIL("OpenIndexFile: not an ISAM index file");
  }

  ISAM_openFiles[fd].used = 1;
  strcpy(ISAM_openFiles[fd].name, IndexFileName);
  ISAM_openFiles[fd].metaBlock = block;     /* μένει pinned μέχρι το Close */
  ISAM_openFiles[fd].info = info;
  memset(&ISAM_openFiles[fd].iter, 0, sizeof(ISAM_Iterator));

  *IndexFileDesc = fd;
  return ISAM_OK;
}

ISAM_ErrorCode ISAM_CloseIndexFile(int IndexFileDesc) {
  if (IndexFileDesc < 0 || IndexFileDesc >= BF_MAX_OPEN_FILES || !ISAM_openFiles[IndexFileDesc].used)
    FAIL("CloseIndexFile: file is not open");

  ISAM_OpenFile *f = &ISAM_openFiles[IndexFileDesc];
  BF_Block_SetDirty(f->metaBlock);
  BF_UnpinBlock(f->metaBlock);
  BF_Block_Destroy(&f->metaBlock);
  f->used = 0;
  f->info = NULL;

  if (BF_CloseFile(IndexFileDesc) != BF_OK) FAIL("CloseIndexFile: BF_CloseFile failed");
  return ISAM_OK;
}

void ISAM_PrintError(char *ErrorString) {
  fprintf(stderr, "%s: %s\n", ErrorString ? ErrorString : "ISAM error", lastError);
}

/* Κλείνει ό,τι αρχείο έχει μείνει ανοιχτό */
void ISAM_Close(void) {
  for (int i = 0; i < BF_MAX_OPEN_FILES; i++)
    if (ISAM_openFiles[i].used) ISAM_CloseIndexFile(i);
}

/* Προσθέτει το (entryValue, *entryBlockID) στο τέλος του 1ου επιπέδου
 * entryBlockID δείχνει σε int. Σε ταξινομημένο ευρετήριο (στατική δομή) -> ISAM_ERROR */
ISAM_ErrorCode ISAM_InsertEntry(int IndexFileDesc, void *entryValue, void *entryBlockID) {
  if (IndexFileDesc < 0 || IndexFileDesc >= BF_MAX_OPEN_FILES || !ISAM_openFiles[IndexFileDesc].used)
    FAIL("InsertEntry: file is not open");
  if (entryValue == NULL || entryBlockID == NULL) FAIL("InsertEntry: NULL argument");

  ISAM_info *info = ISAM_openFiles[IndexFileDesc].info;
  if (info->sorted) FAIL("InsertEntry: index is static (already sorted)");

  BF_Block *block;
  char *data = NULL;
  int cnt = 0;
  int needNew = (info->l1Count == 0);

  BF_Block_Init(&block);

  if (!needNew) {
    int last = info->l1First + info->l1Count - 1;      /* τελευταίο block 1ου επιπέδου */
    if (ISAM_GetBlock(IndexFileDesc, last, block) != BF_OK) {
      BF_Block_Destroy(&block);
      FAIL("InsertEntry: cannot read last block");
    }
    data = BF_Block_GetData(block);
    memcpy(&cnt, data, sizeof(int));
    if (cnt >= info->entriesPerBlock) {               /* γεμάτο: unpin και νέο block */
      BF_UnpinBlock(block);
      needNew = 1;
    }
  }

  if (needNew) {
    if (ISAM_AllocateBlock(IndexFileDesc, block) != BF_OK) {
      BF_Block_Destroy(&block);
      FAIL("InsertEntry: cannot allocate block");
    }
    data = BF_Block_GetData(block);
    cnt = 0;
    memcpy(data, &cnt, sizeof(int));
    info->l1Count++;
  }

   /* Γράψιμο του entry: κλειδί (μηδενισμένο padding για strings) + blockID */
  char *e = data + ISAM_BLOCK_HEADER + cnt * info->entrySize;
  memset(e, 0, info->entrySize);
  if (info->attrType == ISAM_KEY_INT)
    memcpy(e, entryValue, sizeof(int));
  else
    memcpy(e, entryValue, strnlen((const char *)entryValue, info->attrLen));
  memcpy(e + info->attrLen, entryBlockID, sizeof(int));

  cnt++;
  memcpy(data, &cnt, sizeof(int));
  info->numEntries++;

   BF_Block_SetDirty(block);
  BF_UnpinBlock(block);
  BF_Block_Destroy(&block);
  BF_Block_SetDirty(ISAM_openFiles[IndexFileDesc].metaBlock);
  return ISAM_OK;
}
  

        
/* ======================================================================
 * ΜΕΡΟΣ ΤΟΥ ΣΥΝΑΔΕΛΦΟΥ: ISAM_SortAscending και ISAM_GetNextEntry
 * Προς το παρόν είναι stubs, ώστε να χτίζεται το πρόγραμμα.
 * ====================================================================== */

ISAM_ErrorCode ISAM_SortAscending(int IndexFileDesc) {
  (void)IndexFileDesc;
  FAIL("SortAscending: not implemented yet");
}

ISAM_ErrorCode ISAM_GetNextEntry(int IndexFileDesc, void *value, int operation, int *retBlockID) {
  (void)IndexFileDesc; (void)value; (void)operation; (void)retBlockID;
  FAIL("GetNextEntry: not implemented yet");
}
