#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bf.h"
#include "hp_file.h"
#include "record.h"
#include "block_records.h"

// Τα αρχεία βάσης δημιουργούνται στον κατάλογο DBs/ του project */
#define DB_FILE "DBs/myheap.db"

 
// Σε περίπτωση σφάλματος εκτυπώνει μήνυμα και τερματίζει το πρόγραμμα
 
#define CALL_OR_DIE(call)                                             \
  {                                                                   \
    HP_ErrorCode code = call;                                         \
    if (code != HP_OK) {                                              \
      fprintf(stderr, "Σφάλμα στη γραμμή %d: %s\n", __LINE__, #call); \
      exit(EXIT_FAILURE);                                             \
    }                                                                 \
  }
 
/* Διαβάζει τις εγγραφές από το αρχείο κειμένου και τις εισάγει στο αρχείο σωρού.
   Κάθε γραμμή έχει τη μορφή: id firstname lastname postcode city
   Επιστρέφει το πλήθος των εγγραφών που εισήχθησαν. 
*/
static int loadRecords(int fileDesc, const char *inputFile, Record *first) {
  FILE *in = fopen(inputFile, "r");
  
  if (in == NULL) {
    perror(inputFile);
    exit(EXIT_FAILURE);
  }
 
  char line[256];
  int lineNo = 0, inserted = 0;
  
  while (fgets(line, sizeof(line), in) != NULL) {
    lineNo++;
    Record r;
    memset(&r, 0, sizeof(Record));
 
    // Τα πλάτη (%24s κλπ.) προστατεύουν τα πεδία της Record από υπερχείλιση
    if (sscanf(line, "%d %24s %19s %d %19s", &r.id, r.firstname, r.lastname,&r.postcode, r.city) != 5) {
      fprintf(stderr, "Παραλείπεται η γραμμή %d (μη έγκυρη μορφή)\n", lineNo);
      continue;
    }
 
    CALL_OR_DIE(HP_InsertEntry(fileDesc, r));
    if (inserted == 0) *first = r;
    inserted++;
  }
  fclose(in);
  return inserted;
}

int main(int argc, char *argv[]) {
  if (argc != 3 || strcmp(argv[1], "-i") != 0) {
    fprintf(stderr, "Χρήση: %s -i <αρχείο εισόδου>\n", argv[0]);
    return EXIT_FAILURE;
  }
 
  BF_Init(LRU);
 
  // Το HP_CreateFile αποτυγχάνει αν το αρχείο υπάρχει, οπότε ξεκινάμε καθαρά
  remove(DB_FILE);
  CALL_OR_DIE(HP_CreateFile(DB_FILE));
 
  int fileDesc;
  CALL_OR_DIE(HP_OpenFile(DB_FILE, &fileDesc));
 
  Record first;
  int n = loadRecords(fileDesc, argv[2], &first);
  
  printf("Εισήχθησαν %d εγγραφές\n", n);
  
  if (n == 0) {
    CALL_OR_DIE(HP_CloseFile(fileDesc));
    BF_Close();
    return EXIT_SUCCESS;
  }
 
  printf("\n--- Όλες οι εγγραφές ---\n");
  CALL_OR_DIE(HP_PrintAllEntries(fileDesc, "id", NULL));
 
  printf("\n--- Εγγραφές με id = %d ---\n", first.id);
  int id = first.id;
  CALL_OR_DIE(HP_PrintAllEntries(fileDesc, "id", &id));
 
  printf("\n--- Εγγραφές με city = %s ---\n", first.city);
  CALL_OR_DIE(HP_PrintAllEntries(fileDesc, "city", first.city));
 
  printf("\n--- HP_GetEntry ---\n");
  Record r;
 
  if (HP_GetEntry(fileDesc, 1, 0, &r) == HP_OK) {
    printf("Μπλοκ 1, θέση 0: ");
    printRecord(r);
  }

  if (HP_GetEntry(fileDesc, 1, RECORDS_PER_BLOCK, &r) != HP_OK)
    printf("Μπλοκ 1, θέση %d: δεν υπάρχει εγγραφή (αναμενόμενο)\n", RECORDS_PER_BLOCK);
  
  if (HP_GetEntry(fileDesc, 9999, 0, &r) != HP_OK)
    printf("Μπλοκ 9999: δεν υπάρχει (αναμενόμενο)\n");
 
  // Ο iterator επιστρέφει μία-μία τις εγγραφές με το συγκεκριμένο id.
  // Μετά το HP_EOF ξεκινά πάλι από την αρχή. 
  for (int round = 1; round <= 2; round++) {
    printf("\n--- HP_GetNextRecordWithID, id = %d (γύρος %d) ---\n", id, round);
    
    int found = 0;
    HP_ErrorCode code;
    
    while ((code = HP_GetNextRecordWithID(fileDesc, &r, &id)) == HP_OK) {
      printRecord(r);
      found++;
    }
    printf("%d εγγραφές, τέλος: %s\n", found, code == HP_EOF ? "HP_EOF" : "σφάλμα");
  }
 
  CALL_OR_DIE(HP_CloseFile(fileDesc));
  BF_Close();
  return EXIT_SUCCESS;
}
