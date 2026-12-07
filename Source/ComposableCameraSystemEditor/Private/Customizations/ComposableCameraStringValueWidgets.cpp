// Copyright 2026 Sulley. All Rights Reserved.

#include "Customizations/ComposableCameraStringValueWidgets.h"

#include "DetailLayoutBuilder.h"
#include "SEnumCombo.h"
#include "Styling/SlateColor.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SNumericEntryBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "ComposableCameraStringValueWidgets"

namespace ComposableCameraStringValueWidgets
{
	namespace Private
	{
		void ParseComponents(const FString& Str, int32 NumComponents, bool bIsRotator, TArray<double, TInlineAllocator<4>>& Out)
		{
			Out.Init(0.0, NumComponents);
			if (Str.IsEmpty())
			{
				return;
			}

			if (NumComponents == 2)
			{
				FVector2D V;
				if (V.InitFromString(Str))
				{
					Out[0] = V.X;
					Out[1] = V.Y;
				}
			}
			else if (NumComponents == 3)
			{
				if (bIsRotator)
				{
					FRotator R;
					if (R.InitFromString(Str))
					{
						Out[0] = R.Pitch;
						Out[1] = R.Yaw;
						Out[2] = R.Roll;
						return;
					}
				}
				FVector V;
				if (V.InitFromString(Str))
				{
					Out[0] = V.X;
					Out[1] = V.Y;
					Out[2] = V.Z;
					return;
				}
				FRotator R;
				if (R.InitFromString(Str))
				{
					Out[0] = R.Pitch;
					Out[1] = R.Yaw;
					Out[2] = R.Roll;
				}
			}
			else if (NumComponents == 4)
			{
				FVector4 V;
				if (V.InitFromString(Str))
				{
					Out[0] = V.X;
					Out[1] = V.Y;
					Out[2] = V.Z;
					Out[3] = V.W;
				}
			}
		}

		FString FormatComponents(const TArray<double, TInlineAllocator<4>>& Components, int32 NumComponents, bool bIsRotator)
		{
			if (NumComponents == 2)
			{
				return FVector2D(Components[0], Components[1]).ToString();
			}
			if (NumComponents == 3)
			{
				return bIsRotator
					? FRotator(Components[0], Components[1], Components[2]).ToString()
					: FVector(Components[0], Components[1], Components[2]).ToString();
			}
			if (NumComponents == 4)
			{
				return FVector4(Components[0], Components[1], Components[2], Components[3]).ToString();
			}
			return FString();
		}

		TSharedRef<SWidget> BuildMultiComponentRow(
			int32 NumComponents,
			const TCHAR* const* Labels,
			bool bIsRotator,
			const FGetStringFn& GetString,
			const FSetStringFn& SetString)
		{
			TSharedRef<SHorizontalBox> Box = SNew(SHorizontalBox);

			for (int32 ComponentIndex = 0; ComponentIndex < NumComponents; ++ComponentIndex)
			{
				TSharedRef<TOptional<double>> DragCache = MakeShared<TOptional<double>>();

				Box->AddSlot()
				.FillWidth(1.f)
				.Padding(ComponentIndex > 0 ? 4.f : 0.f, 0.f, 0.f, 0.f)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					.Padding(0.f, 0.f, 2.f, 0.f)
					[
						SNew(STextBlock)
						.Text(FText::FromString(Labels[ComponentIndex]))
						.Font(IDetailLayoutBuilder::GetDetailFont())
						.ColorAndOpacity(FSlateColor::UseSubduedForeground())
					]
					+ SHorizontalBox::Slot()
					.FillWidth(1.f)
					[
						SNew(SNumericEntryBox<double>)
						.AllowSpin(true)
						.MinDesiredValueWidth(40.f)
						.Value_Lambda([GetString, NumComponents, bIsRotator, ComponentIndex, DragCache]() -> TOptional<double>
						{
							if (DragCache->IsSet())
							{
								return DragCache->GetValue();
							}
							TArray<double, TInlineAllocator<4>> Components;
							ParseComponents(GetString(), NumComponents, bIsRotator, Components);
							return Components.IsValidIndex(ComponentIndex) ? Components[ComponentIndex] : 0.0;
						})
						.OnValueChanged_Lambda([DragCache](double NewValue)
						{
							*DragCache = NewValue;
						})
						.OnValueCommitted_Lambda([GetString, SetString, NumComponents, bIsRotator, ComponentIndex, DragCache](double NewValue, ETextCommit::Type)
						{
							DragCache->Reset();
							TArray<double, TInlineAllocator<4>> Components;
							ParseComponents(GetString(), NumComponents, bIsRotator, Components);
							if (Components.IsValidIndex(ComponentIndex))
							{
								Components[ComponentIndex] = NewValue;
							}
							SetString(FormatComponents(Components, NumComponents, bIsRotator));
						})
					]
				];
			}

			return Box;
		}
	}

	TSharedRef<SWidget> BuildTransformStringValueWidget(
		FGetStringFn GetString,
		FSetStringFn SetString)
	{
		auto ParseTransform = [](const FString& Str) -> FTransform
		{
			FTransform Result = FTransform::Identity;
			if (!Str.IsEmpty())
			{
				Result.InitFromString(Str);
			}
			return Result;
		};

		auto BuildRow = [GetString, SetString, ParseTransform](
			const FText& RowLabel,
			TFunction<FVector(const FTransform&)> Getter,
			TFunction<void(FTransform&, const FVector&)> Setter) -> TSharedRef<SWidget>
		{
			static const TCHAR* XYZ[] = { TEXT("X"), TEXT("Y"), TEXT("Z") };
			TSharedRef<SHorizontalBox> Row = SNew(SHorizontalBox);

			Row->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.f, 0.f, 6.f, 0.f)
			[
				SNew(STextBlock)
				.Text(RowLabel)
				.Font(IDetailLayoutBuilder::GetDetailFont())
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				.MinDesiredWidth(52.f)
			];

			for (int32 ComponentIndex = 0; ComponentIndex < 3; ++ComponentIndex)
			{
				TSharedRef<TOptional<double>> DragCache = MakeShared<TOptional<double>>();

				Row->AddSlot()
				.FillWidth(1.f)
				.Padding(ComponentIndex > 0 ? 4.f : 0.f, 0.f, 0.f, 0.f)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					.Padding(0.f, 0.f, 2.f, 0.f)
					[
						SNew(STextBlock)
						.Text(FText::FromString(XYZ[ComponentIndex]))
						.Font(IDetailLayoutBuilder::GetDetailFont())
						.ColorAndOpacity(FSlateColor::UseSubduedForeground())
					]
					+ SHorizontalBox::Slot()
					.FillWidth(1.f)
					[
						SNew(SNumericEntryBox<double>)
						.AllowSpin(true)
						.MinDesiredValueWidth(40.f)
						.Value_Lambda([GetString, ParseTransform, Getter, ComponentIndex, DragCache]() -> TOptional<double>
						{
							if (DragCache->IsSet())
							{
								return DragCache->GetValue();
							}
							const FVector Vec = Getter(ParseTransform(GetString()));
							return Vec[ComponentIndex];
						})
						.OnValueChanged_Lambda([DragCache](double NewValue)
						{
							*DragCache = NewValue;
						})
						.OnValueCommitted_Lambda([GetString, SetString, ParseTransform, Getter, Setter, ComponentIndex, DragCache](double NewValue, ETextCommit::Type)
						{
							DragCache->Reset();
							FTransform Transform = ParseTransform(GetString());
							FVector Vec = Getter(Transform);
							Vec[ComponentIndex] = NewValue;
							Setter(Transform, Vec);
							SetString(Transform.ToString());
						})
					]
				];
			}

			return Row;
		};

		return SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 1.f)
			[
				BuildRow(
					LOCTEXT("TransformLocation", "Location"),
					[](const FTransform& T) -> FVector { return T.GetTranslation(); },
					[](FTransform& T, const FVector& V) { T.SetTranslation(V); })
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 1.f)
			[
				BuildRow(
					LOCTEXT("TransformRotation", "Rotation"),
					[](const FTransform& T) -> FVector
					{
						const FRotator R = T.Rotator();
						return FVector(R.Pitch, R.Yaw, R.Roll);
					},
					[](FTransform& T, const FVector& V)
					{
						T.SetRotation(FRotator(V.X, V.Y, V.Z).Quaternion());
					})
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 1.f)
			[
				BuildRow(
					LOCTEXT("TransformScale", "Scale"),
					[](const FTransform& T) -> FVector { return T.GetScale3D(); },
					[](FTransform& T, const FVector& V) { T.SetScale3D(V); })
			];
	}

	TSharedRef<SWidget> BuildTypedStringValueWidget(
		EComposableCameraPinType PinType,
		UScriptStruct* StructType,
		UEnum* EnumType,
		FGetStringFn GetString,
		FSetStringFn SetString,
		const FText& UnsupportedObjectText,
		const FText& UnsupportedDelegateText,
		const FText& MissingEnumText)
	{
		switch (PinType)
		{
		case EComposableCameraPinType::Bool:
		{
			return SNew(SCheckBox)
				.IsChecked_Lambda([GetString]() -> ECheckBoxState
				{
					return GetString().Equals(TEXT("true"), ESearchCase::IgnoreCase)
						? ECheckBoxState::Checked
						: ECheckBoxState::Unchecked;
				})
				.OnCheckStateChanged_Lambda([SetString](ECheckBoxState NewState)
				{
					SetString(NewState == ECheckBoxState::Checked ? FString(TEXT("true")) : FString(TEXT("false")));
				});
		}

		case EComposableCameraPinType::Int32:
		{
			TSharedRef<TOptional<int32>> DragCache = MakeShared<TOptional<int32>>();
			return SNew(SNumericEntryBox<int32>)
				.AllowSpin(true)
				.MinDesiredValueWidth(60.f)
				.Value_Lambda([GetString, DragCache]() -> TOptional<int32>
				{
					if (DragCache->IsSet())
					{
						return DragCache->GetValue();
					}
					const FString Val = GetString();
					return Val.IsEmpty() ? 0 : FCString::Atoi(*Val);
				})
				.OnValueChanged_Lambda([DragCache](int32 NewValue)
				{
					*DragCache = NewValue;
				})
				.OnValueCommitted_Lambda([SetString, DragCache](int32 NewValue, ETextCommit::Type)
				{
					DragCache->Reset();
					SetString(FString::FromInt(NewValue));
				});
		}

		case EComposableCameraPinType::Float:
		{
			TSharedRef<TOptional<float>> DragCache = MakeShared<TOptional<float>>();
			return SNew(SNumericEntryBox<float>)
				.AllowSpin(true)
				.MinDesiredValueWidth(60.f)
				.Value_Lambda([GetString, DragCache]() -> TOptional<float>
				{
					if (DragCache->IsSet())
					{
						return DragCache->GetValue();
					}
					const FString Val = GetString();
					return Val.IsEmpty() ? 0.f : FCString::Atof(*Val);
				})
				.OnValueChanged_Lambda([DragCache](float NewValue)
				{
					*DragCache = NewValue;
				})
				.OnValueCommitted_Lambda([SetString, DragCache](float NewValue, ETextCommit::Type)
				{
					DragCache->Reset();
					SetString(FString::SanitizeFloat(NewValue));
				});
		}

		case EComposableCameraPinType::Double:
		{
			TSharedRef<TOptional<double>> DragCache = MakeShared<TOptional<double>>();
			return SNew(SNumericEntryBox<double>)
				.AllowSpin(true)
				.MinDesiredValueWidth(60.f)
				.Value_Lambda([GetString, DragCache]() -> TOptional<double>
				{
					if (DragCache->IsSet())
					{
						return DragCache->GetValue();
					}
					const FString Val = GetString();
					return Val.IsEmpty() ? 0.0 : FCString::Atod(*Val);
				})
				.OnValueChanged_Lambda([DragCache](double NewValue)
				{
					*DragCache = NewValue;
				})
				.OnValueCommitted_Lambda([SetString, DragCache](double NewValue, ETextCommit::Type)
				{
					DragCache->Reset();
					SetString(FString::Printf(TEXT("%.6f"), NewValue));
				});
		}

		case EComposableCameraPinType::Vector2D:
		{
			static const TCHAR* Labels[] = { TEXT("X"), TEXT("Y") };
			return Private::BuildMultiComponentRow(2, Labels, /*bIsRotator=*/false, GetString, SetString);
		}

		case EComposableCameraPinType::Vector3D:
		{
			static const TCHAR* Labels[] = { TEXT("X"), TEXT("Y"), TEXT("Z") };
			return Private::BuildMultiComponentRow(3, Labels, /*bIsRotator=*/false, GetString, SetString);
		}

		case EComposableCameraPinType::Vector4:
		{
			static const TCHAR* Labels[] = { TEXT("X"), TEXT("Y"), TEXT("Z"), TEXT("W") };
			return Private::BuildMultiComponentRow(4, Labels, /*bIsRotator=*/false, GetString, SetString);
		}

		case EComposableCameraPinType::Rotator:
		{
			static const TCHAR* Labels[] = { TEXT("P"), TEXT("Y"), TEXT("R") };
			return Private::BuildMultiComponentRow(3, Labels, /*bIsRotator=*/true, GetString, SetString);
		}

		case EComposableCameraPinType::Transform:
		{
			return BuildTransformStringValueWidget(MoveTemp(GetString), MoveTemp(SetString));
		}

		case EComposableCameraPinType::Name:
		{
			return SNew(SEditableTextBox)
				.Text_Lambda([GetString]() -> FText
				{
					return FText::FromString(GetString());
				})
				.OnTextCommitted_Lambda([SetString](const FText& NewText, ETextCommit::Type CommitType)
				{
					if (CommitType != ETextCommit::OnCleared)
					{
						SetString(NewText.ToString());
					}
				})
				.HintText(LOCTEXT("NameHint", "Enter FName"))
				.SelectAllTextWhenFocused(true)
				.ClearKeyboardFocusOnCommit(false);
		}

		case EComposableCameraPinType::Enum:
		{
			if (!EnumType)
			{
				return SNew(STextBlock)
					.Text(MissingEnumText)
					.Font(IDetailLayoutBuilder::GetDetailFontItalic())
					.ColorAndOpacity(FSlateColor::UseSubduedForeground());
			}

			return SNew(SEnumComboBox, EnumType)
				.CurrentValue_Lambda([GetString, EnumType]() -> int32
				{
					const FString Val = GetString();
					if (Val.IsEmpty() || !EnumType)
					{
						return 0;
					}
					int64 Parsed = EnumType->GetValueByNameString(Val);
					if (Parsed == INDEX_NONE)
					{
						Parsed = Val.IsNumeric() ? FCString::Atoi64(*Val) : 0;
					}
					return static_cast<int32>(Parsed);
				})
				.OnEnumSelectionChanged_Lambda([SetString, EnumType](int32 NewIndex, ESelectInfo::Type)
				{
					if (EnumType)
					{
						const FName EntryName = EnumType->GetNameByValue(static_cast<int64>(NewIndex));
						SetString(EntryName.ToString());
					}
				})
				.Font(IDetailLayoutBuilder::GetDetailFont());
		}

		case EComposableCameraPinType::Actor:
		case EComposableCameraPinType::Object:
		{
			return SNew(STextBlock)
				.Text(UnsupportedObjectText)
				.Font(IDetailLayoutBuilder::GetDetailFontItalic())
				.ColorAndOpacity(FSlateColor::UseSubduedForeground());
		}

		case EComposableCameraPinType::Delegate:
		{
			return SNew(STextBlock)
				.Text(UnsupportedDelegateText)
				.ColorAndOpacity(FSlateColor::UseSubduedForeground());
		}

		case EComposableCameraPinType::Struct:
		default:
		{
			const FText Hint = StructType
				? FText::Format(LOCTEXT("StructHint", "ImportText format for {0}"), FText::FromString(StructType->GetName()))
				: LOCTEXT("DefaultHint", "Enter value as text");

			return SNew(SEditableTextBox)
				.Text_Lambda([GetString]() -> FText
				{
					return FText::FromString(GetString());
				})
				.OnTextCommitted_Lambda([SetString](const FText& NewText, ETextCommit::Type CommitType)
				{
					if (CommitType != ETextCommit::OnCleared)
					{
						SetString(NewText.ToString());
					}
				})
				.HintText(Hint)
				.SelectAllTextWhenFocused(true)
				.ClearKeyboardFocusOnCommit(false);
		}
		}
	}
}

#undef LOCTEXT_NAMESPACE
