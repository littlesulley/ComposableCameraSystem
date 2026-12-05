// Copyright 2026 Sulley. All Rights Reserved.
#include "ComposableCameraK2ParameterPins.h"
#include "EdGraph/EdGraphPin.h"

namespace ComposableCameraK2ParameterPins
{
	static const TCHAR* Prefix = TEXT("__CCS_Parameter_");
	FName PinName(FName Name) { return FName(*(FString(Prefix) + Name.ToString())); }
	FName ParameterName(FName Name)
	{
		const FString Text = Name.ToString();
		return Text.StartsWith(Prefix) ? FName(*Text.RightChop(FCString::Strlen(Prefix))) : NAME_None;
	}
	static void RenameTree(UEdGraphPin& Pin)
	{
		Pin.PinName = PinName(Pin.PinName);
		for (UEdGraphPin* Child : Pin.SubPins) if (Child) RenameTree(*Child);
	}
	void MigrateLegacyPins(TConstArrayView<UEdGraphPin*> OldPins,
		TConstArrayView<FName> Parameters, TConstArrayView<FName> FixedInputs)
	{
		TSet<FName> SeenFixedInputs;
		for (UEdGraphPin* Pin : OldPins)
		{
			if (!Pin || Pin->ParentPin || Pin->Direction != EGPD_Input) continue;
			// Legacy nodes created fixed controls first, then dynamic roots. Keep
			// that first control even when an asset parameter has the same name.
			if (FixedInputs.Contains(Pin->PinName) && !SeenFixedInputs.Contains(Pin->PinName))
			{
				SeenFixedInputs.Add(Pin->PinName);
				continue;
			}
			if (Parameters.Contains(Pin->PinName)) RenameTree(*Pin);
		}
	}
}
