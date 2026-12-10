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
  (void)indexName; (void)value; (void)op; (void)onlyCount;

  if (dom < 0 || dom > 4) { fprintf(stderr, "Το -d πρέπει να είναι 0..4\n"); return EXIT_FAILURE; }
  if (rel == NULL) { usage(argv[0]); return EXIT_FAILURE; }

  BF_Init(LRU);
  int rc;
  if (input != NULL) {
    rc = create_mode(input, rel, dom);
  } else {
    fprintf(stderr, "Η αναζήτηση δεν έχει υλοποιηθεί ακόμα\n");
    rc = EXIT_FAILURE;
  }
  ISAM_Close();
  BF_Close();
  printf(">> Total I/Os: %ld\n", ISAM_ioCount);
  return rc;
}
