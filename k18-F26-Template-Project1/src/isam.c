#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "isam.h"

ISAM_OpenFile ISAM_openFiles[BF_MAX_OPEN_FILES];
long ISAM_ioCount = 0;
static const char *lastError = "no error";

#define FAIL(msg) do { lastError = (msg); return ISAM_ERROR; } while (0)

static int matchKey(const ISAM_info *info, const void *key, int op, const void *target) {
  int cmp = ISAM_KeyCompare(info, key, target);
  if (op == ISAM_OP_EQUAL)      return (cmp == 0);
  if (op == ISAM_OP_LESS)       return (cmp < 0);
  if (op == ISAM_OP_GREATER)    return (cmp > 0);
  return 0;
}

static int findStartL1Block(int fd, ISAM_info *info, const void *target, int op) {
  int startL1 = info->l1First;
  BF_Block *block;
  BF_Block_Init(&block);

  for (int i = 0; i < info->l2Count; i++) {
    int L2BlockNum = info->l2First + i;
    if (ISAM_GetBlock(fd, L2BlockNum, block) != BF_OK) {
      BF_Block_Destroy(&block);
      return -1;
    }

    char *data = BF_Block_GetData(block);
    int count;
    memcpy(&count, data, sizeof(int));

    int stop = 0;
    for (int start = 0; start < count; start ++) {
      char *entry = data + ISAM_BLOCK_HEADER + start * info->entrySize;
      int l1Ptr;
      memcpy(&l1Ptr, entry + info->attrLen, sizeof(int));

      int cmp = ISAM_KeyCompare(info, entry, target);

      if ((op == ISAM_OP_EQUAL && cmp < 0) || (op == ISAM_OP_GREATER && cmp <= 0)) {
        startL1 = l1Ptr;
      } else {
        stop = 1;
        break;
      }
    }
    BF_UnpinBlock(block);
    if (stop) break;
  }
  BF_Block_Destroy(&block);
  return startL1;
}

static char *sortEntryPtr(BF_Block **blocks, const ISAM_info *info, int idx) {
  int b = idx / info->entriesPerBlock;
  int s = idx % info->entriesPerBlock;
  return BF_Block_GetData(blocks[b]) + ISAM_BLOCK_HEADER + s * info->entrySize;
}

static void sortSwapEntries(char *a, char *b, int entrySize) {
  char tmp[ISAM_MAX_KEY + sizeof(int)];
  memcpy(tmp, a, entrySize);
  memcpy(a, b, entrySize);
  memcpy(b, tmp, entrySize);
}

static void sortSiftDown(BF_Block **blocks, const ISAM_info *info, int start, int end) {
  int root = start;
  while (2 * root + 1 <= end) {
    int child = 2 * root + 1;
    int swapIdx = root;

    char *pSwap = sortEntryPtr(blocks, info, swapIdx);
    char *pChild = sortEntryPtr(blocks, info, child);
    if (ISAM_KeyCompare(info, pSwap, pChild) < 0) {
      swapIdx = child;
      pSwap = pChild;
    }
    if (child + 1 <= end) {
      char *pRight = sortEntryPtr(blocks, info, child + 1);
      if (ISAM_KeyCompare(info, pSwap, pRight) < 0) {
        swapIdx = child + 1;
        pSwap = pRight;
      }
    }
    if (swapIdx == root) return;
    sortSwapEntries(sortEntryPtr(blocks, info, root), pSwap, info->entrySize);
    root = swapIdx;
  }
}

static void sortHeapSortBlocks(BF_Block **blocks, const ISAM_info *info, int totalEntries) {
  if (totalEntries <= 1) return;
  for (int start = (totalEntries - 2) / 2; start >= 0; start--)
    sortSiftDown(blocks, info, start, totalEntries - 1);

  for (int end = totalEntries - 1; end > 0; end--) {
    sortSwapEntries(sortEntryPtr(blocks, info, 0),
                    sortEntryPtr(blocks, info, end), info->entrySize);
    sortSiftDown(blocks, info, 0, end - 1);
  }
}

static void freeSortBuffers(BF_Block **buf, int *pinned, int K) {
  for (int i = 0; i < K; i++) {
    if (pinned[i]) {
      BF_UnpinBlock(buf[i]);
      pinned[i] = 0;
    }
    BF_Block_Destroy(&buf[i]);
  }
}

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
  if (IndexFileDesc < 0 || IndexFileDesc >= BF_MAX_OPEN_FILES || !ISAM_openFiles[IndexFileDesc].used)
    FAIL("SortAscending: file is not open");

    ISAM_OpenFile *file = &ISAM_openFiles[IndexFileDesc];
    ISAM_info *info = file->info;

    if (info->sorted) return ISAM_OK;
    if (info->l1Count == 0) {
      info->sorted = 1;
      BF_Block_SetDirty(file->metaBlock);
      return ISAM_OK;
    }

    int K = ISAM_BUFFERS_FOR_SORTING;
    if (K < 3) FAIL("SortAscending: ISAM_BUFFERS_FOR_SORTING must be >= 3");

    BF_Block *buf[ISAM_BUFFERS_FOR_SORTING];
    int pinned[ISAM_BUFFERS_FOR_SORTING];
    for (int i = 0; i < K; i++) {
      BF_Block_Init(&buf[i]);
      pinned[i] = 0;
    }

    for (int bStart = 0; bStart < info->l1Count; bStart += K) {
      int m = info->l1Count - bStart;
      if (m > K) m = K;

      int totalEntries = 0;
      for (int i = 0; i < m; i++) {
        if (ISAM_GetBlock(IndexFileDesc, info->l1First + bStart + i, buf[i]) != BF_OK) {
          freeSortBuffers(buf, pinned, K);
          FAIL("SortAscending: error reading L1 block");
        }
        pinned [i] = 1;
        int count;
        memcpy(&count, BF_Block_GetData(buf[i]), sizeof(int));
        totalEntries += count;
      }

      sortHeapSortBlocks(buf, info, totalEntries);

      for (int i = 0; i < m; i++) {
        BF_Block_SetDirty(buf[i]);
        BF_UnpinBlock(buf[i]);
        pinned[i] = 0;
      }
    }
  
  int runLen = K;
  if (runLen < info->l1Count) {
    char tmpName[2][280];
    int tmpFd[2] = {-1, -1};
    snprintf(tmpName[0], sizeof(tmpName[0]), "%s.sort0.tmp", file->name);
    snprintf(tmpName[1], sizeof(tmpName[1]), "%s.sort1.tmp", file->name);

    int srcFd = IndexFileDesc;
    int srcBase = info->l1First;
    int srcTmpIdx = -1;
    int dstImpldx = 0;

    int W = K - 1;
    int inBlockOff[ISAM_BUFFERS_FOR_SORTING];
    int inRunBlocks[ISAM_BUFFERS_FOR_SORTING];
    int inRunStart[ISAM_BUFFERS_FOR_SORTING];
    int inSlot[ISAM_BUFFERS_FOR_SORTING];
    int inCount[ISAM_BUFFERS_FOR_SORTING];

    while (runLen < info->l1Count) {
      remove(tmpName[dstImpldx]);
      if (BF_CreateFile(tmpName[dstImpldx]) != BF_OK ||
          BF_OpenFile(tmpName[dstImpldx], &tmpFd[dstImpldx]) != BF_OK) {
        freeSortBuffers(buf, pinned, K);
        remove(tmpName[dstImpldx]);
        if (srcTmpIdx >= 0) {
          BF_CloseFile(tmpFd[srcTmpIdx]);
          remove(tmpName[srcTmpIdx]);
        }
        FAIL("SortAscending: cannot create merge temp file");
      }
      int numRuns = (info->l1Count + runLen -1) / runLen;
      for (int rStart = 0; rStart < numRuns; rStart += W) {
        int w = numRuns - rStart;
        if (w > W) w = W;

        for (int i = 0; i < w; i++) {
          int rIdx = rStart + i;
          inRunStart[i] = srcBase + rIdx * runLen;
          int rem = info->l1Count - rIdx * runLen;
          inRunBlocks[i] = (rem < runLen) ? rem : runLen;
          inBlockOff[i] = 0;
          inSlot[i] = 0;
          
          if (ISAM_GetBlock(srcFd, inRunStart[i], buf[i]) != BF_OK) {
            freeSortBuffers(buf, pinned, K);
            if (srcTmpIdx >= 0) {
              BF_CloseFile(tmpFd[srcTmpIdx]);
              remove(tmpName[srcTmpIdx]);
            }
            BF_CloseFile(tmpFd[dstImpldx]);
            remove(tmpName[dstImpldx]);
            FAIL("SortAscending: error reading run during merge");
          }
          pinned[i] = 1;
          memcpy(&inCount[i], BF_Block_GetData(buf[i]), sizeof(int));
        }

        if (ISAM_AllocateBlock(tmpFd[dstImpldx], buf[W]) != BF_OK) {
          freeSortBuffers(buf, pinned, K);
          if (srcTmpIdx >= 0) {
            BF_CloseFile(tmpFd[srcTmpIdx]);
            remove(tmpName[srcTmpIdx]);
          }
          BF_CloseFile(tmpFd[dstImpldx]);
          remove(tmpName[dstImpldx]);
          FAIL("SortAscending: error allocating merge output block");
        }
        pinned[W] = 1;
        char *outData = BF_Block_GetData(buf[W]);
        memset(outData, 0, BF_BLOCK_SIZE);
        int outCount = 0;

        while (1) {
          int best = -1;
          char *bestEntry = NULL;

          for (int i = 0; i < w; i++) {
            if (inSlot[i] >= inCount[i]) continue;
            char *cand = BF_Block_GetData(buf[i]) + ISAM_BLOCK_HEADER + inSlot[i] * info->entrySize;
            if (best == -1 || ISAM_KeyCompare(info, cand, bestEntry) < 0) {
              best = i;
              bestEntry = cand;
            }
          }
          if (best == -1) break;

          if (outCount >= info->entriesPerBlock) {
            memcpy(outData, &outCount, sizeof(int));
            BF_Block_SetDirty(buf[W]);
            BF_UnpinBlock(buf[W]);
            pinned[W] = 0;

            if (ISAM_AllocateBlock(tmpFd[dstImpldx], buf[W]) != BF_OK) {
              freeSortBuffers(buf, pinned, K);
              if ( srcTmpIdx >= 0) {
                BF_CloseFile(tmpFd[dstImpldx]);
                remove(tmpName[dstImpldx]);
              }
              BF_CloseFile(tmpFd[dstImpldx]);
              remove(tmpName[dstImpldx]);
              FAIL("SortAscending: error allocating merge output block");
            }
            pinned[W] = 1;
            outData = BF_Block_GetData(buf[W]);
            memset(outData, 0, BF_BLOCK_SIZE);
            outCount = 0;
          }
          memcpy(outData + ISAM_BLOCK_HEADER + outCount * info->entrySize, bestEntry, info->entrySize);
          outCount++;
          inSlot[best]++;

          if (inSlot[best] >= inCount[best]) {
            BF_UnpinBlock(buf[best]);
            pinned[best] = 0;
            inBlockOff[best]++;
            if (inBlockOff[best] < inRunBlocks[best]) {
              if (ISAM_GetBlock(srcFd, inRunStart[best] + inBlockOff[best], buf[best]) != BF_OK) {
                freeSortBuffers(buf, pinned, K);
                if (srcTmpIdx >= 0) {
                  BF_CloseFile(tmpFd[dstImpldx]);
                  remove(tmpName[dstImpldx]);
                }
                FAIL("SortAscending: error advancing run block");
              }
              pinned[best] = 1;
              memcpy(&inCount[best], BF_Block_GetData(buf[best]), sizeof(int));
              inSlot[best] = 0;
            } else {
              inCount[best] = 0;
            }
          }
        }
        memcpy(outData, &outCount, sizeof(int));
        BF_Block_SetDirty(buf[W]);
        BF_UnpinBlock(buf[W]);
        pinned[W] = 0;
      }
      if (srcTmpIdx >= 0) {
        BF_CloseFile(tmpFd[srcTmpIdx]);
        remove(tmpName[srcTmpIdx]);
        tmpFd[srcTmpIdx] = -1;
      }
      srcFd = tmpFd[dstImpldx];
      srcBase = 0;
      srcTmpIdx = dstImpldx;
      dstImpldx = 1 - dstImpldx;
      runLen *= W;
    }
    
    for (int i = 0; i < info->l1Count; i++) {
      if (ISAM_GetBlock(srcFd, i, buf[0]) != BF_OK) {
        freeSortBuffers(buf, pinned, K);
        BF_CloseFile(srcFd);
        remove(tmpName[srcTmpIdx]);
        FAIL("SortAscending: error copying sorted L1 back");
      }
      pinned[0] = 1;
      if (ISAM_GetBlock(IndexFileDesc, info->l1First + i, buf[1]) != BF_OK) {
        freeSortBuffers(buf, pinned, K);
        BF_CloseFile(srcFd);
        remove(tmpName[srcTmpIdx]);
        FAIL("SortAscending: error copying sorted L1 back");
      }
      pinned[1] = 1;

      memcpy(BF_Block_GetData(buf[1]), BF_Block_GetData(buf[0]), BF_BLOCK_SIZE);
      BF_Block_SetDirty(buf[1]);

      BF_UnpinBlock(buf[0]);
      pinned[0] = 0;

      BF_UnpinBlock(buf[1]);
      pinned[1] = 0;
    }
    BF_CloseFile(srcFd);
    remove(tmpName[srcTmpIdx]);
  }

  info->l2First = info->l1First + info->l1Count;
  info->l2Count = 0;

  int l2Count = 0;
  char *l2Data = NULL;

  for (int i = 0; i < info->l1Count; i++) {
    int l1BlockNum = info->l1First + i;
    if (ISAM_GetBlock(IndexFileDesc, l1BlockNum, buf[0]) != BF_OK) {
      freeSortBuffers(buf, pinned, K);
      FAIL("SortAscending: error reading L1 to build L2");
    }
    pinned[0] = 1;

    char *l1Data = BF_Block_GetData(buf[0]);
    int count1;
    memcpy(&count1, l1Data, sizeof(int));

    if (count1 > 0 ) {
      if (!pinned[1] || l2Count >= info->entriesPerBlock) {
        if (pinned[1]) {
          memcpy(l2Data, &l2Count, sizeof(int));
          BF_Block_SetDirty(buf[1]);
          BF_UnpinBlock(buf[1]);
          pinned[1] = 0;
        }
        if (ISAM_AllocateBlock(IndexFileDesc, buf[1]) != BF_OK) {
          freeSortBuffers(buf, pinned, K);
          FAIL("SortAscending: error allocating L2 block");
        }
        pinned[1] = 1;
        info->l2Count++;
        l2Data = BF_Block_GetData(buf[1]);
        memset(l2Data, 0, BF_BLOCK_SIZE);
        l2Count = 0;
      }
      char *firstKey = l1Data + ISAM_BLOCK_HEADER;
      char *l2Entry = l2Data + ISAM_BLOCK_HEADER + l2Count * info->entrySize;
      memcpy(l2Entry, firstKey, info->attrLen);
      memcpy(l2Entry + info->attrLen, &l1BlockNum, sizeof(int));
      l2Count++;
    }
    BF_UnpinBlock(buf[0]);
    pinned[0] = 0;
  }
  if (pinned[1]) {
    memcpy(l2Data, &l2Count, sizeof(int));
    BF_Block_SetDirty(buf[1]);
    BF_UnpinBlock(buf[1]);
    pinned[1] = 0;
  }
  freeSortBuffers(buf, pinned, K);

  info->sorted = 1;
  memset(&file->iter, 0, sizeof(ISAM_Iterator));
  BF_Block_SetDirty(file->metaBlock);
  return ISAM_OK;
}

ISAM_ErrorCode ISAM_GetNextEntry(int IndexFileDesc, void *value, int operation, int *retBlockID) {
  if (IndexFileDesc < 0 || IndexFileDesc >= BF_MAX_OPEN_FILES || !ISAM_openFiles[IndexFileDesc].used)
    FAIL("GetNextEntry: file is not open");
  if (value == NULL || retBlockID == NULL)
    FAIL("GetNextEntry: NULL argument");
  if (operation != ISAM_OP_EQUAL && operation != ISAM_OP_LESS && operation != ISAM_OP_GREATER)
    FAIL("GetNextEntry: invalid operator");

  ISAM_OpenFile *file = &ISAM_openFiles[IndexFileDesc];
  ISAM_info *info = file->info;
  ISAM_Iterator *it = &file->iter;

  int sameQuery = it->active && (it->op == operation) && (ISAM_KeyCompare(info, it->value, value) == 0);
  if (!sameQuery) {
    memset(it, 0, sizeof(ISAM_Iterator));
    it->active = 1;
    it->op = operation;
    if (info->attrType == ISAM_KEY_INT)
      memcpy(it->value, value, sizeof(int));
    else 
      memcpy(it->value, value, strnlen((const char *)value, info->attrLen));

    it->slot = 0;
    if (info->l1Count == 0) {
      it->active = 0;
      return ISAM_EOVAL;
    }

    if (info->sorted && info->l2Count > 0 && operation != ISAM_OP_LESS) {
      it->block = findStartL1Block(IndexFileDesc, info, it->value, operation);
      if (it->block < 0) {
        it->active = 0;
        FAIL("GetNextEntry: error reading 2nd level");
      }
    } else {
      it->block = info->l1First;
    }
  }

  int l1End = info->l1First + info->l1Count;
  BF_Block *block;
  BF_Block_Init(&block);

  while (it->block < l1End) {
    if (ISAM_GetBlock(IndexFileDesc, it->block, block) != BF_OK) {
      BF_Block_Destroy(&block);
      it->active = 0;
      FAIL("GetNextEntry: cannot read L1 block");
    }

    char *data = BF_Block_GetData(block);
    int count;
    memcpy(&count, data, sizeof(int));

    while (it->slot < count) {
      char *entry = data + ISAM_BLOCK_HEADER + it->slot * info->entrySize;
      int cmp = ISAM_KeyCompare(info, entry, it->value);

      if (info->sorted) {
        if ((operation == ISAM_OP_EQUAL && cmp > 0) ||
            (operation == ISAM_OP_LESS && cmp >= 0))  {
          BF_UnpinBlock(block);
          BF_Block_Destroy(&block);
          it->active = 0;
          return ISAM_EOVAL;
        }
      }
      if (matchKey(info, entry, operation, it->value)) {
        memcpy(retBlockID, entry + info->attrLen, sizeof(int));
        it->slot++;
        BF_UnpinBlock(block);
        BF_Block_Destroy(&block);
        return ISAM_OK;
      }
      it->slot++;
    }
    BF_UnpinBlock(block);
    it->block++;
    it->slot = 0;
  }
  BF_Block_Destroy(&block);
  it->active = 0;
  return ISAM_EOVAL;
}
