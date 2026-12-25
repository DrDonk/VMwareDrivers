/** @file
  Userspace tests for VmwareNvram value, id and attribute decoding.

  Copyright (C) 2026-2027, David Parsons. All rights reserved.<BR>
  SPDX-License-Identifier: BSD-3-Clause
**/


#include <Uefi.h>

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>

#include "VmwareNvramInternal.h"

#include <stdio.h>
#include <string.h>

STATIC UINTN  mFailures = 0;
STATIC UINTN  mTests    = 0;

STATIC
VOID
ExpectBytes (
  IN CONST CHAR8  *TypeName,
  IN CONST CHAR8  *Encoded,
  IN CONST VOID   *Expected,
  IN UINTN        ExpectedSize
  )
{
  EFI_STATUS   Status;
  VMW_NV_TYPE  Type;
  VOID         *Data;
  UINTN        DataSize;

  ++mTests;
  Type   = VmwNvParseType (TypeName);
  Status = VmwNvDecodeValue (Type, Encoded, &Data, &DataSize);
  if (EFI_ERROR (Status) || (DataSize != ExpectedSize) || (CompareMem (Data, Expected, DataSize) != 0)) {
    printf ("FAIL %-8s \"%s\" status=%d size=%u expected=%u\n", TypeName ? TypeName : "(null)", Encoded, (int)EFI_ERROR (Status), (unsigned)DataSize, (unsigned)ExpectedSize);
    ++mFailures;
  }

  if (!EFI_ERROR (Status)) {
    FreePool (Data);
  }
}

STATIC
VOID
ExpectReject (
  IN CONST CHAR8  *TypeName,
  IN CONST CHAR8  *Encoded
  )
{
  EFI_STATUS   Status;
  VMW_NV_TYPE  Type;
  VOID         *Data;
  UINTN        DataSize;

  ++mTests;
  Type = VmwNvParseType (TypeName);
  if (Type == VmwNvTypeInvalid) {
    return;
  }

  Status = VmwNvDecodeValue (Type, Encoded, &Data, &DataSize);
  if (!EFI_ERROR (Status)) {
    printf ("FAIL %-8s \"%s\" accepted (size %u), expected rejection\n", TypeName, Encoded, (unsigned)DataSize);
    ++mFailures;
    FreePool (Data);
  }
}

STATIC
VOID
TestValues (
  VOID
  )
{
  STATIC CONST UINT16  Utf16[] = { 'E', 'N', 0 };

  // string = OC plist <string>: NUL-terminated
  ExpectBytes ("string", "-v", "-v\0", 3);
  ExpectBytes (NULL, "-v", "-v\0", 3);
  ExpectBytes ("", "-v", "-v\0", 3);
  ExpectBytes ("STRING", "", "\0", 1);

  // ascii = macOS nvram tool: no terminator
  ExpectBytes ("ascii", "-v keepsyms=1", "-v keepsyms=1", 13);

  // percent = `nvram -p` output
  ExpectBytes ("percent", "%67%00%00%00", "\x67\x00\x00\x00", 4);
  ExpectBytes ("percent", "abc%2Fdef", "abc/def", 7);
  ExpectReject ("percent", "bad%4");
  ExpectReject ("percent", "bad%zz");

  // utf16
  ExpectBytes ("utf16", "EN", Utf16, sizeof (Utf16));
  ExpectReject ("utf16", "\xC3\xA9");

  // hex / data
  ExpectBytes ("hex", "67000000", "\x67\x00\x00\x00", 4);
  ExpectBytes ("data", "0x DE AD be ef", "\xDE\xAD\xBE\xEF", 4);
  ExpectBytes ("hex", "<00010203>", "\x00\x01\x02\x03", 4);
  ExpectBytes ("hex", "", "", 0);
  ExpectReject ("hex", "123");
  ExpectReject ("hex", "12g4");

  // base64 = plist <data> body
  ExpectBytes ("base64", "ZwAAAA==", "\x67\x00\x00\x00", 4);
  ExpectBytes ("base64", "AQID\nBA==", "\x01\x02\x03\x04", 4);
  ExpectReject ("base64", "!!!!");

  // integer = OC plist <integer>: 32-bit LE, signed allowed
  ExpectBytes ("integer", "103", "\x67\x00\x00\x00", 4);
  ExpectBytes ("integer", "0x67", "\x67\x00\x00\x00", 4);
  ExpectBytes ("integer", "-1", "\xFF\xFF\xFF\xFF", 4);
  ExpectBytes ("integer", "-2147483648", "\x00\x00\x00\x80", 4);
  ExpectBytes ("integer", "4294967295", "\xFF\xFF\xFF\xFF", 4);
  ExpectReject ("integer", "4294967296");
  ExpectReject ("integer", "-2147483649");
  ExpectReject ("integer", "12abc");
  ExpectReject ("integer", "");
  ExpectReject ("integer", "-");

  ExpectBytes ("uint8", "255", "\xFF", 1);
  ExpectReject ("uint8", "256");
  ExpectReject ("uint8", "-1");
  ExpectBytes ("uint16", "0x1234", "\x34\x12", 2);
  ExpectBytes ("uint32", " 0xDEADBEEF ", "\xEF\xBE\xAD\xDE", 4);
  ExpectBytes ("uint64", "0x0102030405060708", "\x08\x07\x06\x05\x04\x03\x02\x01", 8);
  ExpectReject ("uint64", "0x");

  // bool
  ExpectBytes ("bool", "true", "\x01", 1);
  ExpectBytes ("boolean", "OFF", "\x00", 1);
  ExpectReject ("bool", "maybe");

  // unknown type
  ++mTests;
  if (VmwNvParseType ("float") != VmwNvTypeInvalid) {
    printf ("FAIL unknown type accepted\n");
    ++mFailures;
  }

  ++mTests;
  if (VmwNvParseType ("Delete") != VmwNvTypeDelete) {
    printf ("FAIL delete type\n");
    ++mFailures;
  }
}

STATIC
VOID
TestIds (
  VOID
  )
{
  STATIC CONST EFI_GUID  AppleBoot = {
    0x7C436110, 0xAB2A, 0x4BBB, { 0xA8, 0x80, 0xFE, 0x41, 0x99, 0x5C, 0x9F, 0x82 }
  };
  EFI_STATUS             Status;
  EFI_GUID               Guid;
  CHAR16                 *Name;

  ++mTests;
  Status = VmwNvParseVariableId ("7C436110-AB2A-4BBB-A880-FE41995C9F82:boot-args", &Guid, &Name);
  if (EFI_ERROR (Status) || !CompareGuid (&Guid, &AppleBoot) || (StrCmp (Name, L"boot-args") != 0)) {
    printf ("FAIL id boot-args\n");
    ++mFailures;
  }

  if (!EFI_ERROR (Status)) {
    FreePool (Name);
  }

  ++mTests;
  Status = VmwNvParseVariableId ("7c436110-ab2a-4bbb-a880-fe41995c9f82:a:b ", &Guid, &Name);
  if (EFI_ERROR (Status) || (StrCmp (Name, L"a:b") != 0)) {
    printf ("FAIL id with colon in name\n");
    ++mFailures;
  }

  if (!EFI_ERROR (Status)) {
    FreePool (Name);
  }

  CONST CHAR8  *Bad[] = {
    "boot-args",
    "7C436110-AB2A-4BBB-A880-FE41995C9F82",
    "7C436110-AB2A-4BBB-A880-FE41995C9F82:",
    "7C436110-AB2A-4BBB-A880-FE41995C9F8:boot-args",
    "ZC436110-AB2A-4BBB-A880-FE41995C9F82:boot-args",
    "7C436110-AB2A-4BBB-A880-FE41995C9F82:bad\x01name",
  };
  UINTN        Index;

  for (Index = 0; Index < ARRAY_SIZE (Bad); ++Index) {
    ++mTests;
    Status = VmwNvParseVariableId (Bad[Index], &Guid, &Name);
    if (!EFI_ERROR (Status)) {
      printf ("FAIL id accepted: %s\n", Bad[Index]);
      ++mFailures;
      FreePool (Name);
    }
  }
}

STATIC
VOID
TestAttributes (
  VOID
  )
{
  struct {
    CONST CHAR8    *Input;
    BOOLEAN        Ok;
    UINT32         Expected;
  } Cases[] = {
    { NULL,       TRUE,  VMWNV_ATTR_NV       },
    { "",         TRUE,  VMWNV_ATTR_NV       },
    { "NV",       TRUE,  VMWNV_ATTR_NV       },
    { "volatile", TRUE,  VMWNV_ATTR_VOLATILE },
    { "0x7",      TRUE,  7                   },
    { "6",        TRUE,  6                   },
    { "3",        TRUE,  3                   },
    { "0x27",     FALSE, 0                   },
    { "4",        FALSE, 0                   },
    { "5",        FALSE, 0                   },
    { "junk",     FALSE, 0                   },
  };
  UINTN       Index;
  EFI_STATUS  Status;
  UINT32      Attributes;

  for (Index = 0; Index < ARRAY_SIZE (Cases); ++Index) {
    ++mTests;
    Status = VmwNvParseAttributes (Cases[Index].Input, &Attributes);
    if (  (EFI_ERROR (Status) == Cases[Index].Ok)
       || (Cases[Index].Ok && (Attributes != Cases[Index].Expected)))
    {
      printf ("FAIL attr \"%s\"\n", Cases[Index].Input ? Cases[Index].Input : "(null)");
      ++mFailures;
    }
  }
}

STATIC
VOID
TestHexNumber32 (
  VOID
  )
{
  STATIC CONST struct {
    CONST CHAR8    *Input;
    BOOLEAN        Ok;
    UINT32         Expected;
  } Parse[] = {
    { "0x6f",        TRUE,  0x6F       },
    { " 0X6F ",      TRUE,  0x6F       },
    { "0x0000006F",  TRUE,  0x6F       },
    { "0xFFFFFFFF",  TRUE,  0xFFFFFFFF },
    { "0x0",         TRUE,  0          },
    { "0x6f000000",  TRUE,  0x6F000000 },   // valid number; the driver only warns
    { "0x",          FALSE, 0          },
    { "6f",          FALSE, 0          },
    { "103",         FALSE, 0          },   // decimal refused
    { "6f000000",    FALSE, 0          },   // byte string refused
    { "0x100000000", FALSE, 0          },   // 9 digits
    { "0x6g",        FALSE, 0          },
    { "-0x1",        FALSE, 0          },
    { "0x 6f",       FALSE, 0          },
    { "",            FALSE, 0          },
  };
  STATIC CONST struct {
    CONST CHAR8    *Input;
    BOOLEAN        Ok;
    UINT32         Expected;
  } Guess[] = {
    { "6f000000",    TRUE,  0x6F  },
    { "6F 00 00 00", TRUE,  0x6F  },
    { "<ef0f0000>",  TRUE,  0xFEF },
    { "EAAAAA==",    TRUE,  0x10  },   // OpenCore's default <data>
    { "bwAAAA==",    TRUE,  0x6F  },
    { "6f00",        FALSE, 0     },
    { "zz",          FALSE, 0     },
    { "",            FALSE, 0     },
  };
  UINTN   Index;
  UINT32  Value;
  BOOLEAN Ok;

  for (Index = 0; Index < ARRAY_SIZE (Parse); ++Index) {
    ++mTests;
    Value = 0xDEADBEEF;
    Ok    = VmwNvParseHexNumber32 (Parse[Index].Input, &Value);
    if ((Ok != Parse[Index].Ok) || (Ok && (Value != Parse[Index].Expected))) {
      printf ("FAIL hex32 \"%s\" ok=%d value=0x%x\n", Parse[Index].Input, Ok, Value);
      ++mFailures;
    }
  }

  for (Index = 0; Index < ARRAY_SIZE (Guess); ++Index) {
    ++mTests;
    Value = 0xDEADBEEF;
    Ok    = VmwNvGuessLeBytes32 (Guess[Index].Input, &Value);
    if ((Ok != Guess[Index].Ok) || (Ok && (Value != Guess[Index].Expected))) {
      printf ("FAIL guess \"%s\" ok=%d value=0x%x\n", Guess[Index].Input, Ok, Value);
      ++mFailures;
    }
  }
}

STATIC
VOID
TestCompactSplit (
  VOID
  )
{
  STATIC CONST struct {
    CONST CHAR8    *In;
    BOOLEAN        Compact;
    CONST CHAR8    *Id;
    CONST CHAR8    *Type;     // NULL = default
    CONST CHAR8    *Attr;     // NULL = none
    CONST CHAR8    *Value;    // NULL = no ':'
  } Cases[] = {
    { "7C436110-AB2A-4BBB-A880-FE41995C9F82:boot-args=string:-v",           TRUE,  "7C436110-AB2A-4BBB-A880-FE41995C9F82:boot-args",     "string", NULL,       "-v"         },
    { "7C436110-AB2A-4BBB-A880-FE41995C9F82:prev-lang:kbd=ascii:en-GB:2",   TRUE,  "7C436110-AB2A-4BBB-A880-FE41995C9F82:prev-lang:kbd", "ascii",  NULL,       "en-GB:2"    },
    { "7C436110-AB2A-4BBB-A880-FE41995C9F82:x=ascii,volatile:a=b:c",        TRUE,  "7C436110-AB2A-4BBB-A880-FE41995C9F82:x",             "ascii",  "volatile", "a=b:c"      },
    { " 7C436110-AB2A-4BBB-A880-FE41995C9F82:x = hex , 0x6 : 0102",         TRUE,  "7C436110-AB2A-4BBB-A880-FE41995C9F82:x",             "hex",    "0x6",      " 0102"      },
    { "7C436110-AB2A-4BBB-A880-FE41995C9F82:x=:hello",                      TRUE,  "7C436110-AB2A-4BBB-A880-FE41995C9F82:x",             NULL,     NULL,       "hello"      },
    { "7C436110-AB2A-4BBB-A880-FE41995C9F82:x=delete:",                     TRUE,  "7C436110-AB2A-4BBB-A880-FE41995C9F82:x",             "delete", NULL,       ""           },
    { "7C436110-AB2A-4BBB-A880-FE41995C9F82:x=delete",                      TRUE,  "7C436110-AB2A-4BBB-A880-FE41995C9F82:x",             "delete", NULL,       NULL         },
    { "7C436110-AB2A-4BBB-A880-FE41995C9F82:x=string:",                     TRUE,  "7C436110-AB2A-4BBB-A880-FE41995C9F82:x",             "string", NULL,       ""           },
    { "7C436110-AB2A-4BBB-A880-FE41995C9F82:boot-args",                     FALSE, NULL, NULL, NULL, NULL },
    { "7C436110-AB2A-4BBB-A880-FE41995C9F82=x:y",                           FALSE, NULL, NULL, NULL, NULL },   // '=' must come after "<GUID>:"
    { "short=x:y",                                                           FALSE, NULL, NULL, NULL, NULL },
  };
  UINTN       Index;
  EFI_STATUS  Status;
  CHAR8       *Id, *Type, *Attr, *Value;

#define SAME(a, b)  (((a) == NULL && (b) == NULL) || ((a) != NULL && (b) != NULL && AsciiStrCmp ((a), (b)) == 0))

  for (Index = 0; Index < ARRAY_SIZE (Cases); ++Index) {
    ++mTests;
    if (VmwNvIsCompactEntry (Cases[Index].In) != Cases[Index].Compact) {
      printf ("FAIL compact detect \"%s\"\n", Cases[Index].In);
      ++mFailures;
      continue;
    }

    Status = VmwNvSplitCompactEntry (Cases[Index].In, &Id, &Type, &Attr, &Value);
    ++mTests;
    if (!Cases[Index].Compact) {
      if (Status != EFI_INVALID_PARAMETER) {
        printf ("FAIL split accepted \"%s\"\n", Cases[Index].In);
        ++mFailures;
      }

      continue;
    }

    if (  EFI_ERROR (Status) || !SAME (Id, Cases[Index].Id) || !SAME (Type, Cases[Index].Type)
       || !SAME (Attr, Cases[Index].Attr) || !SAME (Value, Cases[Index].Value))
    {
      printf (
        "FAIL split \"%s\" -> id=%s type=%s attr=%s value=%s\n",
        Cases[Index].In,
        Id ? Id : "(null)",
        Type ? Type : "(null)",
        Attr ? Attr : "(null)",
        Value ? Value : "(null)"
        );
      ++mFailures;
    }

    if (Id != NULL) {
      FreePool (Id);
    }

    if (Type != NULL) {
      FreePool (Type);
    }

    if (Attr != NULL) {
      FreePool (Attr);
    }

    if (Value != NULL) {
      FreePool (Value);
    }
  }
}


STATIC
VOID
ExpectCloak (
  IN CONST CHAR8  *Current,
  IN UINTN        CurrentSize,
  IN BOOLEAN      Cloak,
  IN CONST CHAR8  *Expected,
  IN UINTN        ExpectedSize
  )
{
  EFI_STATUS  Status;
  CHAR8       *Result;
  UINTN       ResultSize;

  ++mTests;
  Result = NULL;
  Status = VmwNvCloakRevpatch (Current, CurrentSize, Cloak, &Result, &ResultSize);
  if (  EFI_ERROR (Status) || (ResultSize != ExpectedSize) || (CompareMem (Result, Expected, ExpectedSize) != 0)
     || (Result[ResultSize] != '\0'))
  {
    printf (
      "FAIL cloak=%d \"%.*s\" -> \"%.*s\" (%u bytes), expected \"%.*s\" (%u bytes)\n",
      Cloak,
      (int)CurrentSize,
      Current ? Current : "",
      (int)ResultSize,
      Result ? Result : "",
      (unsigned)ResultSize,
      (int)ExpectedSize,
      Expected,
      (unsigned)ExpectedSize
      );
    ++mFailures;
  }

  if (Result != NULL) {
    FreePool (Result);
  }
}

#define CL(Cur, Cloak, Exp)  ExpectCloak ((Cur), (Cur) ? sizeof (Cur) - 1 : 0, (Cloak), (Exp), sizeof (Exp) - 1)

STATIC
VOID
TestCloak (
  VOID
  )
{
  // the two values from the RestrictEvents default
  CL ("sbvmm,asset", TRUE, "sbvmm,asset,novmm");
  CL ("sbvmm,asset", FALSE, "sbvmm,asset");
  CL ("sbvmm,asset,novmm", TRUE, "sbvmm,asset,novmm");
  CL ("sbvmm,asset,novmm", FALSE, "sbvmm,asset");
  // missing or empty: start from the default
  ExpectCloak (NULL, 0, TRUE, "sbvmm,asset,novmm", 17);
  ExpectCloak (NULL, 0, FALSE, "sbvmm,asset", 11);
  ExpectCloak ("", 0, TRUE, "sbvmm,asset,novmm", 17);
  ExpectCloak ("\0", 1, FALSE, "sbvmm,asset\0", 12);
  // other flags kept as written, in order; every novmm removed wherever it is
  CL ("sbvmm,auto", TRUE, "sbvmm,auto,novmm");
  CL ("novmm,sbvmm,asset", FALSE, "sbvmm,asset");
  CL ("sbvmm,novmm,asset", TRUE, "sbvmm,asset,novmm");
  CL ("sbvmm, novmm ,asset,novmm", FALSE, "sbvmm,asset");
  CL ("sbvmm, asset", FALSE, "sbvmm, asset");
  CL ("asset", TRUE, "asset,novmm");
  // only exact flag names: novmmx / NOVMM are other flags
  CL ("novmmx,NOVMM", FALSE, "novmmx,NOVMM");
  // nothing left: empty (the driver deletes the variable)
  CL ("novmm", FALSE, "");
  ExpectCloak ("novmm\0", 6, FALSE, "", 0);
  CL ("novmm", TRUE, "novmm");
  // a NUL-terminated value stays NUL-terminated
  ExpectCloak ("sbvmm,asset\0", 12, TRUE, "sbvmm,asset,novmm\0", 18);
  ExpectCloak ("sbvmm,asset,novmm\0", 18, FALSE, "sbvmm,asset\0", 12);
  // empty items are kept
  CL (",asset", FALSE, ",asset");
  CL ("asset,,sbvmm", TRUE, "asset,,sbvmm,novmm");
}

int
main (
  int   argc,
  char  *argv[]
  )
{
  TestValues ();
  TestIds ();
  TestAttributes ();
  TestHexNumber32 ();
  TestCompactSplit ();
  TestCloak ();

  printf ("%u tests, %u failures\n", (unsigned)mTests, (unsigned)mFailures);
  return mFailures == 0 ? 0 : 1;
}
