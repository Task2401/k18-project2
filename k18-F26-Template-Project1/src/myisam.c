#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "bf.h"
#include "hp_file.h"
#include "record.h"
#include "block_records.h"
#include "isam.h"

/* Domains: 0=id, 1=firstname, 2=lastname, 3=postcode, 4=city */
static const char *ATTR_NAME[5] = {"id", "firstname", "lastname", "postcode", "city"};
static const int   ATTR_LEN[5]  = {4, 25, 20, 4, 20};

/* Δείκτης στο πεδίο του record που αντιστοιχεί στο domain */
static void *attr_ptr(Record *r, int d) {
  switch (d) {
    case 0:  return &r->id;
    case 1:  return r->firstname;
    case 2:  return r->lastname;
    case 3:  return &r->postcode;
    default: return r->city;
  }
}

static void usage(const char *prog) {
  fprintf(stderr, "Δημιουργία: %s -i inputfile.txt -r relationname [-d 0..4]\n", prog);
  fprintf(stderr, "Ευρετήριο:  %s -r relationname [-d 0..4]\n", prog);
  fprintf(stderr, "Αναζήτηση:  %s -r relationname -x indexfile [-o 1|2|3] -v value [-y]\n", prog);
}

/* Δημιουργία αρχείου δεδομένων και ευρετηρίου από ένα αρχείο κειμένου */
static int create_mode(const char *input, const char *rel, int dom) {
  char dataFile[256], indexFile[320];
  snprintf(dataFile, sizeof(dataFile), "DBs/%s.db", rel);
  snprintf(indexFile, sizeof(indexFile), "%s-%s.isam", dataFile, ATTR_NAME[dom]);

  FILE *in = fopen(input, "r");
  if (in == NULL) { perror(input); return EXIT_FAILURE; }

  /* ξεκινάμε καθαρά: τα Create αποτυγχάνουν αν τα αρχεία υπάρχουν */
  remove(dataFile);
  remove(indexFile);

  int hfd, ifd;
  if (HP_CreateFile(dataFile) != HP_OK || HP_OpenFile(dataFile, &hfd) != HP_OK) {
    fprintf(stderr, "Σφάλμα: δεν δημιουργήθηκε το αρχείο δεδομένων %s\n", dataFile);
    return EXIT_FAILURE;
  }
  if (ISAM_CreateIndex(dataFile, ATTR_NAME[dom], ATTR_LEN[dom]) != ISAM_OK ||
      ISAM_OpenIndexFile(indexFile, &ifd) != ISAM_OK) {
    ISAM_PrintError("create index");
    return EXIT_FAILURE;
  }

  char line[256];
  int lineNo = 0, inserted = 0;
  while (fgets(line, sizeof(line), in) != NULL) {
    lineNo++;
    Record r;
    memset(&r, 0, sizeof(Record));
    if (sscanf(line, "%d %24s %19s %d %19s", &r.id, r.firstname, r.lastname, &r.postcode, r.city) != 5) {
      fprintf(stderr, "Παραλείπεται η γραμμή %d (μη έγκυρη μορφή)\n", lineNo);
      continue;
    }
    if (HP_InsertEntry(hfd, r) != HP_OK) {
      fprintf(stderr, "Σφάλμα στο HP_InsertEntry (γραμμή %d)\n", lineNo);
      return EXIT_FAILURE;
    }
    /* η εγγραφή μπήκε στο τελευταίο block του αρχείου δεδομένων */
    int n;
    BF_GetBlockCounter(hfd, &n);
    int blockID = n - 1;
    if (ISAM_InsertEntry(ifd, attr_ptr(&r, dom), &blockID) != ISAM_OK) {
      ISAM_PrintError("ISAM_InsertEntry");
      return EXIT_FAILURE;
    }
    inserted++;
  }
  fclose(in);
  printf("Εισήχθησαν %d εγγραφές, ευρετήριο: %s\n", inserted, indexFile);

  /* 2η φάση: ταξινόμηση και δημιουργία του 2ου επιπέδου */
  if (ISAM_SortAscending(ifd) != ISAM_OK) ISAM_PrintError("ISAM_SortAscending");

  ISAM_CloseIndexFile(ifd);
  HP_CloseFile(hfd);
  return EXIT_SUCCESS;
}

static int matchRec(const Record *rec, int dom, int op, const char *valStr) {
  int cmp;
  
  if (dom == 0) 
    cmp = rec->id - atoi(valStr);
  else if (dom == 3) 
    cmp = rec->postcode - atoi(valStr);
  else {
    const char *field = (dom == 1) ? rec->firstname : (dom == 2 ? rec->lastname : rec->city);
    cmp = strncmp(field, valStr, ATTR_LEN[dom]);
  }
  return (op == 1) ? (cmp == 0) : (op == 2) ? (cmp < 0) : (cmp > 0);
}

static void scanBlock(int heapFd, int blockID, int dom, int op, const char *valStr, int onlyCount, int *foundCount) {
  BF_Block *block;
  BF_Block_Init(&block);

  if (ISAM_GetBlock(heapFd, blockID, block) != BF_OK) {
    BF_Block_Destroy(&block);
    return;
  }

  int count = 0;
  memcpy(&count, BF_Block_GetData(block) + RECORDS_PER_BLOCK * sizeof(Record), sizeof(int));

  for (int slot = 0; slot < count; slot++) {
    Record rec;
    blockGetRecord(block, slot, &rec);

    if (matchRec(&rec, dom, op, valStr)) {
      (*foundCount)++;
      if (!onlyCount)
        printRecord(rec);
    }
  }
  BF_UnpinBlock(block);
  BF_Block_Destroy(&block);
}

static int buildIndexMode(const char *relName, int dom) {
  char dataFile[256], indexFile[320];
  snprintf(dataFile, sizeof(dataFile), "DBs/%s.db", relName);
  snprintf(indexFile, sizeof(indexFile), "%s-%s.isam", dataFile, ATTR_NAME[dom]);

  int heapFd, indexFd, numBlocks = 0;
  if (HP_OpenFile(dataFile, &heapFd) != HP_OK) 
    return EXIT_FAILURE;

  remove(indexFile);
  if (ISAM_CreateIndex(dataFile, ATTR_NAME[dom], ATTR_LEN[dom]) != ISAM_OK ||
      ISAM_OpenIndexFile(indexFile, &indexFd) != ISAM_OK) {
    ISAM_PrintError("build_index");
    HP_CloseFile(heapFd);
    return EXIT_FAILURE;
  }

  BF_GetBlockCounter(heapFd, &numBlocks);
  BF_Block *block;
  BF_Block_Init(&block);

  for (int blockID = 1; blockID < numBlocks; blockID++) {
    if (ISAM_GetBlock(heapFd, blockID, block) != BF_OK)
      break;
    
    int count = 0;
    memcpy(&count, BF_Block_GetData(block) + RECORDS_PER_BLOCK * sizeof(Record), sizeof(int));

    for (int slot = 0; slot < count; slot++) {
      Record rec;
      blockGetRecord(block, slot, &rec);
      ISAM_InsertEntry(indexFd, attr_ptr(&rec, dom), &blockID);
    }
  BF_UnpinBlock(block);
  }
  BF_Block_Destroy(&block);

  if (ISAM_SortAscending(indexFd) != ISAM_OK)
    ISAM_PrintError("ISAM_SortAscending");
  
  ISAM_CloseIndexFile(indexFd);
  HP_CloseFile(heapFd);
  
  return EXIT_SUCCESS;
}

static int searchMode(const char *relName, const char *indexName, int dom, int op, const char *valStr, int onlyCount) {
  char dataFile[256];
  snprintf(dataFile, sizeof(dataFile), "DBs/%s.db", relName);

  int heapFd, numBlocks = 0, foundCount = 0;
  
  if (HP_OpenFile(dataFile, &heapFd) != HP_OK)
    return EXIT_FAILURE;

  BF_GetBlockCounter(heapFd, &numBlocks);

  if (indexName != NULL) {
    char indexPath[320];
    snprintf(indexPath, sizeof(indexPath), access(indexName, F_OK) == 0 ? "%s" : "DBs/%s", indexName);  
    for (int domIDx = 0; domIDx < 5; domIDx++) {
      char suffix[64];
      snprintf(suffix, sizeof(suffix), "-%s.isam", ATTR_NAME[domIDx]);
      if (strlen(indexPath) >= strlen(suffix) &&
           strcmp(indexPath + strlen(indexPath) - strlen(suffix), suffix) == 0) {
        dom = domIDx;
      }
    }
    int indexFd, intVal = atoi(valStr), blockID;

    if (ISAM_OpenIndexFile(indexPath, &indexFd) != ISAM_OK) {
      ISAM_PrintError("OpenIndexFile");
      HP_CloseFile(heapFd);
      return EXIT_FAILURE;
    }

    void *keyPtr = (dom == 0 || dom == 3) ? (void *)&intVal : (void *)valStr;

    int visBytes = (numBlocks / 8) + 1;
    unsigned char visited[visBytes];
    memset(visited, 0, visBytes);

    while (ISAM_GetNextEntry(indexFd, keyPtr, op, &blockID) == ISAM_OK) {
      if (blockID >= 1 && blockID < numBlocks && !(visited[blockID >> 3] & (1 << (blockID & 7)))) {
        visited[blockID >> 3] |= (1 << (blockID & 7));
        scanBlock(heapFd, blockID, dom, op, valStr, onlyCount, &foundCount);
      }
    }
    ISAM_CloseIndexFile(indexFd);
  } else {
    for (int blockID = 1; blockID < numBlocks; blockID++) {
      scanBlock(heapFd, blockID, dom, op, valStr, onlyCount, &foundCount);
    }
  }

  if (onlyCount)
    printf("Total matching records: %d\n", foundCount);
  HP_CloseFile(heapFd);
  return EXIT_SUCCESS;
}


int main(int argc, char *argv[]) {
  const char *input = NULL, *rel = NULL, *indexName = NULL, *value = NULL;
  int dom = 0, op = ISAM_OP_EQUAL, onlyCount = 0, opt;

  while ((opt = getopt(argc, argv, "i:r:d:x:o:v:y")) != -1) {
    switch (opt) {
      case 'i': input = optarg; break;
      case 'r': rel = optarg; break;
      case 'd': dom = atoi(optarg); break;
      case 'x': indexName = optarg; break;
      case 'o': op = atoi(optarg); break;
      case 'v': value = optarg; break;
      case 'y': onlyCount = 1; break;
      default: usage(argv[0]); return EXIT_FAILURE;
    }
  }
 

  if (dom < 0 || dom > 4) { fprintf(stderr, "Το -d πρέπει να είναι 0..4\n"); return EXIT_FAILURE; }
  if (op < 1 || op > 3) { fprintf(stderr, "Το -o πρέπει να είναι 1, 2 ή 3\n"); return EXIT_FAILURE; }
  if (rel == NULL) { usage(argv[0]); return EXIT_FAILURE; }

  BF_Init(LRU);
  int rc;

  if (input != NULL) 
    rc = create_mode(input, rel, dom);

  else if (value != NULL)
    rc = searchMode(rel, indexName, dom, op, value, onlyCount);

  else
    rc = buildIndexMode(rel, dom);
  
  ISAM_Close();
  BF_Close();
  printf(">> Total I/Os: %ld\n", ISAM_ioCount);
  return rc;
}
