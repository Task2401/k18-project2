#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bf.h"
#include "block_records.h"
#include "hp_file.h"
#include "record.h"

/*
 * Πίνακας δεικτών που κρατά στη μνήμη το block 0  για  κάθε
 * για κάθε ανοιχτό αρχείο , με βάση το file descriptos του.
 *
 * */
BF_Block* metadatBlocks[BF_MAX_OPEN_FILES];

/* Βοηθητικό macro: καλεί μια συνάρτηση του επιπέδου BF και, σε περίπτωση
   σφάλματος, εκτυπώνει την περιγραφή του και επιστρέφει HP_ERROR */
#define CALL_BF(call)         \
  {                           \
    BF_ErrorCode code = call; \
    if (code != BF_OK) {      \
      BF_PrintError(code);    \
      return HP_ERROR;        \
    }                         \
  }

/*
 * Δημιουργεί ένα νέο αρχείο Heap και αρχικοποιεί τα μεταδεδομένα του
 * στο πρώτο block (Block 0).
 * 
 * */
HP_ErrorCode HP_CreateFile(const char *fileName) {
  /* TODO: δημιουργήστε το αρχείο, δεσμεύστε το πρώτο μπλοκ και αποθηκεύστε
     εκεί ένα στιγμιότυπο της HP_info */
  int fileDesc;
  BF_Block *block;
    

  // Δημιουργία του αρχείου στο επίπεδο BF 
  if (BF_CreateFile(fileName) != BF_OK)
    return HP_ERROR;

  // Προσωρινό άνοιγμα του αρχείου για να γραφτούν τα αρχικά μεταδεδομένα.
  if (BF_OpenFile(fileName, &fileDesc) != BF_OK) 
    return HP_ERROR;

  // Δέσμευση του πρώτου block (block 0)
  BF_Block_Init(&block);
  if (BF_AllocateBlock(fileDesc, block) != BF_OK) 
    return HP_ERROR;
  
  // Ανάκτηση των δεδομένων του block και εγγραφή της δομής HP_info
  HP_info *info = (HP_info *)BF_Block_GetData(block);

  strcpy(info->type, "HEAP");                   // Αναγνωριστικό τύπου αρχείου
  info->lastBlockID = 0;                        //Δεν υπάρχουν ακόμα data blocks (το 0 είναι meta)
  info->maxRecordsPerBlock = RECORDS_PER_BLOCK;
  info->lastSearchBlockID = -1;                 // Αρχικοποιήση iterator σε ανένεργη κατάσταση
  info->lastSearchSlot = -1;

  // Σήμανση του block ως τροποποιημένο (dirty), unpin και καταστρωφή
  BF_Block_SetDirty(block);
  BF_UnpinBlock(block);
  BF_Block_Destroy(&block);

  // Κλείσιμο του αρχείου
  if (BF_CloseFile(fileDesc) != BF_OK)
    return HP_ERROR;

  return HP_OK;
}
/*
 * Ανοίγει ένα αρχείο Heap , διαβάζει το block μεταδεδομένων,
 * επιβεβαίωνει ότι το έγκυρο αρχείο Heap και το κρατά το block καρφιτσωμένο.
 *
 * */
HP_ErrorCode HP_OpenFile(const char *fileName, int *fileDesc) {
  /* TODO: ανοίξτε το αρχείο, διαβάστε τα μεταδεδομένα από το πρώτο μπλοκ και
     ελέγξτε ότι πρόκειται όντως για αρχείο σωρού */

  // Άνοιγμα αρχείου μέσω επιπέδου BF  
  if (BF_OpenFile(fileName, fileDesc) != BF_OK)
    return HP_ERROR;

  //Φόρτωση του πρώτου block που περιέχει τα μεταδεδομένα
  BF_Block *block;
  BF_Block_Init(&block);

  if (BF_GetBlock(*fileDesc, 0, block) != BF_OK) {
    BF_Block_Destroy(&block);
    BF_CloseFile(*fileDesc);
    return HP_ERROR;
  }

  HP_info *info = (HP_info *)BF_Block_GetData(block);

  // Έλεγχος αν ο τύπος του αρχείου είναι όντως "HEAP"
  if (strcmp(info->type, "HEAP") != 0) {
      BF_UnpinBlock(block);
      BF_Block_Destroy(&block);
      BF_CloseFile(*fileDesc);
      return  HP_ERROR;
  }
  
  // Ο iterator της GetNextRecordWithID ξεκινά από την αρχή σε κάθε άνοιγμα
  info->lastSearchBlockID = -1;
  info->lastSearchSlot = -1;

  // Απόθηκευση του pinned meta block στο πίνακα για γρήγορη πρόσβαση
  metadatBlocks[*fileDesc] = block;
  
  return HP_OK;
}

/*
 * Κλείνει το αρχείο, ξεκαρφιτσώνει το block μεταδεδομένωνέ και αποδεσμεύει τη μνήμη.
 * 
 * */
HP_ErrorCode HP_CloseFile(int fileDesc) {
  /* TODO: γράψτε στον δίσκο ό,τι εκκρεμεί και κλείστε το αρχείο */

  // Έλεγχος αν το αρχείο είναι ανοιχτό  
  BF_Block *metaBlock = metadatBlocks[fileDesc];
  if (metaBlock == NULL)
    return HP_ERROR;

  // Ξεκαρφήτσωμα του Block 0 ώστε να μπορεί να γραφτεί στο δίσκο αν έγινε dirty
  if (BF_UnpinBlock(metaBlock) != BF_OK)
    return  HP_ERROR;

  // Απόδεσμευση της δομής του block και καθαρισμός του πίνακα
  BF_Block_Destroy(&metaBlock);
  metadatBlocks[fileDesc] = NULL;

  // Κλείσιμο του αρχείου μέσω του BF
  if (BF_CloseFile(fileDesc) != BF_OK)
    return HP_ERROR;

  return HP_OK;
}

/*
 * Εισάγει μια νέα εγγραφή στο αρχείο Heap.
 * Αν το τελευταίο block είναι γεμάτο (ή αν δεν υπάρχει), δεσμεύει νέο block.
 * 
 * */
HP_ErrorCode HP_InsertEntry(int fileDesc, Record record) {
  /* TODO: βρείτε ή δεσμεύστε το κατάλληλο μπλοκ και αντιγράψτε εκεί την
     εγγραφή με την blockSetRecord. Μην ξεχάσετε να ενημερώσετε τα
     μεταδεδομένα του αρχείου. */

  // Ανάκτηση των μεταδεδομένων του αρχείου
  BF_Block *metaBlock = metadatBlocks[fileDesc];
  if (metaBlock == NULL)
    return HP_ERROR;
  HP_info *info = (HP_info *)BF_Block_GetData(metaBlock);

  BF_Block *dataBlock;
  BF_Block_Init(&dataBlock);
  
  char *data;
  int count;

  // Έλεγχος αν υπάρχει ήδη τουλάχιστον ένα data block
  if (info->lastBlockID == 0) {
    // Δεν υπάρχει κανένα block δεδομένων: δεσμεύουμε το Block 1
    CALL_BF(BF_AllocateBlock(fileDesc, dataBlock));
    info->lastBlockID = 1;
    
    // Αρχικοποιήση του μετρητή εγγραφών στο τέλος του block σε 0
    data = BF_Block_GetData(dataBlock);
    count = 0;
    memcpy(data + RECORDS_PER_BLOCK * sizeof(Record), &count, sizeof(int));
    
    // Τα μεταδεδομένα άλλαξαν (lastBlockID = 1), άρα σημειώνουμε dirty
    BF_Block_SetDirty(metaBlock);
  } else {
    // Υπάρχουν blocks: φέρνουμε το τελευταίο ενεργό block
    CALL_BF(BF_GetBlock(fileDesc, info->lastBlockID, dataBlock));
  }

  // Ανάγνωση του πλήθους εγγραφών που βρίσκονται ήδη στο block
  data = BF_Block_GetData(dataBlock);
  memcpy(&count, data + RECORDS_PER_BLOCK * sizeof(Record), sizeof(int));

  // Αν το τρέχων block έχει γεμίσει, δεσμεύουμε καινούργιο
  if (count >= RECORDS_PER_BLOCK) {
      CALL_BF(BF_UnpinBlock(dataBlock));    // Ξεκαρφίτσωμα του γεμάτου block
      CALL_BF(BF_AllocateBlock(fileDesc, dataBlock));   // Δέσμευση νέου

      info->lastBlockID++;  // Αύξηση του συνολικού μετρητή blocks
      count = 0;
    
      // Αρχικοποιήση του μετρητή εγγραφών
      data = BF_Block_GetData(dataBlock);
      memcpy(data + RECORDS_PER_BLOCK * sizeof(Record), &count , sizeof(int));

      BF_Block_SetDirty(metaBlock); //Σήμανση metadata ως τροποποιημένα
  }

  // Απόθηκευση της εγγραφής στην πρώτη ελεύθερη θέση (slot)
  blockSetRecord(dataBlock, count, record);

  // Αύξηση και ενημέρωση του μετρητή εγγραφών στο τέλος  του block
  count++;
  memcpy(data + RECORDS_PER_BLOCK * sizeof(Record), &count, sizeof(int));

  // Σημείωση (blockSetRecord) / unpin και αποδέσμευση του data block
  CALL_BF(BF_UnpinBlock(dataBlock));
  BF_Block_Destroy(&dataBlock);

  return HP_OK;
}
/*
 * Εκτυπώνει όλες τις εγγραφές που ταιριάζουν με το κριτήριο (fieldName == value).
 * Αν value == Null , εκτυπώνει όλες ανεξαιρέτως τις εγγραφές του αρχείου.
 * 
 * */
HP_ErrorCode HP_PrintAllEntries(int fileDesc, char *fieldName, void *value) {
  /* TODO: διατρέξτε τα μπλοκ του αρχείου και εκτυπώστε τις εγγραφές που στο
     πεδίο fieldName έχουν τιμή value. Αν value == NULL, εκτυπώστε τις όλες. */

  // Ανάκτηση των μεταδεδομένων
  BF_Block *metaBlock = metadatBlocks[fileDesc];
  if (metaBlock == NULL)
    return HP_ERROR;
  HP_info *info = (HP_info *)BF_Block_GetData(metaBlock);
 
  // Αντιστοίχιση του ονόματος πεδίου σε ακέραιο δείκτη για ταχύτερο έλεγχο
  int field = -1; // 0 id, 1 firstname, 2 lastname, 3 postcode, 4 city 
  if (value != NULL) {
    if (fieldName != NULL) {
      if (strcmp(fieldName, "id") == 0) field = 0;
      else if (strcmp(fieldName, "firstname") == 0) field = 1;
      else if (strcmp(fieldName, "lastname") == 0) field = 2;
      else if (strcmp(fieldName, "postcode") == 0) field = 3;
      else if (strcmp(fieldName, "city") == 0) field = 4;
    }
    if (field < 0) {
      fprintf(stderr, "HP_PrintAllEntries: άγνωστο πεδίο\n");
      return HP_ERROR;
    }
  }
 
  BF_Block *block;
  BF_Block_Init(&block);
 
  // Σάρωση όλων των data blocks (από το 1 μέχρι το lastBlockID)
  for (int blockID = 1; blockID <= info->lastBlockID; blockID++) {
    if (BF_GetBlock(fileDesc, blockID, block) != BF_OK) {
      BF_Block_Destroy(&block);
      return HP_ERROR;
    }
 
    // Ανάγνωση του αριθμού των εγγραφών στο τρέχον block
    int count;
    memcpy(&count, BF_Block_GetData(block) + RECORDS_PER_BLOCK * sizeof(Record), sizeof(int));
    
    // Έλεγχος κάθε εγγραφής μέσα στο block
    for (int slot = 0; slot < count; slot++) {
      Record r;
      blockGetRecord(block, slot, &r);
      int match = 1; // Default: match an value == NULL 
      
      if (value != NULL) {
        switch (field) {
          case 0:  match = (r.id == *(int *)value); break;
          case 1:  match = (strncmp(r.firstname, (char *)value, sizeof(r.firstname)) == 0); break;
          case 2:  match = (strncmp(r.lastname, (char *)value, sizeof(r.lastname)) == 0); break;
          case 3:  match = (r.postcode == *(int *)value); break;
          default: match = (strncmp(r.city, (char *)value, sizeof(r.city)) == 0); break;
        }
      }
      if (match) printRecord(r);
    }
    
    // Ξεκαρφίτσωμα του block μετά την ανάγνωση
    if (BF_UnpinBlock(block) != BF_OK) {
      BF_Block_Destroy(&block);
      return HP_ERROR;
    }
  }
 
  BF_Block_Destroy(&block);
  return HP_OK;
}

/*
 * Επιστρέφει την εγγραφή που βρίσκεται σε συγκεκριμένο blockid και θέση (position)
 *
 * */
HP_ErrorCode HP_GetEntry(int fileDesc, int blockid, int position,
                         Record *record) {
  /* TODO: φέρτε το μπλοκ blockid και διαβάστε την εγγραφή της θέσης position
     με την blockGetRecord */

  if (record == NULL)
    return HP_ERROR;

  // Αρχικοποιήση εξόδου σε μηδενικά για περίπτωση αποτυχίας
  memset(record, 0, sizeof(Record));
 
  BF_Block *metaBlock = metadatBlocks[fileDesc];
  if (metaBlock == NULL)
    return HP_ERROR;
  HP_info *info = (HP_info *)BF_Block_GetData(metaBlock);
 
  // Έλεγχος εγκυρότητας ορίων: τα data blocks από 1 έως lastBlockID
  if (blockid < 1 || blockid > info->lastBlockID || position < 0)
    return HP_ERROR;
 
  // Φόρτωση του επιθυμητού block
  BF_Block *block;
  BF_Block_Init(&block);
  if (BF_GetBlock(fileDesc, blockid, block) != BF_OK) {
    BF_Block_Destroy(&block);
    return HP_ERROR;
  }
 
  // Ανάγνωση του πλήθους ενεργών εγγραφών
  int count;
  memcpy(&count, BF_Block_GetData(block) + RECORDS_PER_BLOCK * sizeof(Record), sizeof(int));
 
  HP_ErrorCode result = HP_ERROR;
  
  // Επιβεβαίωση ότι η ζητούμενη θέση είναι εντός των ορίων των υπαρχόντων εγγραφών
  if (position < count && blockGetRecord(block, position, record) == 0)
    result = HP_OK;
  else
    memset(record, 0, sizeof(Record));
 
  // Αποδέσμευση και unpin του block
  if (BF_UnpinBlock(block) != BF_OK)
    result = HP_ERROR;
  BF_Block_Destroy(&block);
  
  return result;
}
/*
 * Iterator: Επιστρέφει σειριακά την επόμενη εγγραφή που έχει συγκεκριμένο ID.
 * Διατηρέι την κατάσταση αναζήτησης (blockID, slot) μέσα στα μεταδεδομένα (HP_info)
 *
 * */

HP_ErrorCode HP_GetNextRecordWithID(int fileDesc, Record *record, void *value) {
  /* TODO: υλοποιήστε τον iterator. Η κατάσταση του (πού σταμάτησε η
     προηγούμενη κλήση) πρέπει να επιβιώνει ανάμεσα στις κλήσεις. */
  if (record == NULL || value == NULL )
    return HP_ERROR;
  
  BF_Block *metaBlock = metadatBlocks[fileDesc];
  
  if (metaBlock == NULL)
    return HP_ERROR;
  
  HP_info *info = (HP_info *)BF_Block_GetData(metaBlock);
  int id = *(int *)value;
 
  // Καθαρισμός σημείου εκκίνησης:
  // Αν είναι -1, ξεκίνα από την αρχή (Block 1, Slot 0)
  // Αλλιώς συνεχίζει από την ακριβώς επόμενη θέση της προηγούμενης εύρεσης.
  int blockID = 1;
  int slot = 0;
  
  if (info->lastSearchBlockID != -1) {
    blockID = info->lastSearchBlockID;
    slot = info->lastSearchSlot + 1;
  }
 
  BF_Block *block;
  BF_Block_Init(&block);
 
  // Διάσχηση των blocks ξεκινώντας από το τρέχον blockID
  for (; blockID <= info->lastBlockID; blockID++, slot = 0) {
    if (BF_GetBlock(fileDesc, blockID, block) != BF_OK) {
      BF_Block_Destroy(&block);
      return HP_ERROR;
    }
 
    int count;
    memcpy(&count, BF_Block_GetData(block) + RECORDS_PER_BLOCK * sizeof(Record), sizeof(int));
    
    // Έλεγχος των slot του τρέχοντος block.
    for (; slot < count; slot++) {
      Record r;
      blockGetRecord(block, slot, &r);
      
      // Βρέθηκε  ταύτηση ID
      if (r.id == id) {
        *record = r;
        
        // Απόθηκευση της τρέχουσας κατάστασης για την επόμενη κλήση
        info->lastSearchBlockID = blockID;
        info->lastSearchSlot = slot;
        HP_ErrorCode result = (BF_UnpinBlock(block) == BF_OK) ? HP_OK : HP_ERROR;
        BF_Block_Destroy(&block);
        return result;
      }
    }

    if (BF_UnpinBlock(block) != BF_OK) {
      BF_Block_Destroy(&block);
      return HP_ERROR;
    }
  }
 
  // Τέλος του αρχείου: O iterator γυρνά στην αρχική του κατάσταση για την επόμενη αναζήτηση
  BF_Block_Destroy(&block);
  info->lastSearchBlockID = -1;
  info->lastSearchSlot = -1;
  return HP_EOF;
}


