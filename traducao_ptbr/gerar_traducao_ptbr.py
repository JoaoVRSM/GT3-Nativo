import struct
import re
from pathlib import Path

VOL_PATH = Path(r"E:\GT3-Nativo\jogo\1d3a9010cda8\GT3.VOL")
OVERLAY_DIR = Path(r"E:\GT3-Nativo\traducao_ptbr\overlay")
GT3_VOL_ISO_LBA = 1181  # 0x49d in Gran Turismo 3 PAL v1.00.iso

# Verified 0x81 XX glyphs present in GT3 PAL font (from FR/SP/IT/DE text blocks)
GT3_VERIFIED_81 = {
    "À": 0xC0, "Á": 0xC1, "É": 0xC9, "Ó": 0xD3, "Ú": 0xDA,
    "à": 0xE0, "á": 0xE1, "â": 0xE2, "ç": 0xE7, "è": 0xE8,
    "é": 0xE9, "ê": 0xEA, "í": 0xED, "ó": 0xF3, "ô": 0xF4,
    "ú": 0xFA, "º": 0xBA,
}

# Safe ASCII fallback for characters not confirmed in PAL EUC/Latin font
SAFE_FALLBACK = {
    "ã": "a", "Ã": "A", "õ": "o", "Õ": "O",
    "Â": "A", "Ê": "E", "Ô": "O", "Ç": "C",
    "Í": "I", "ª": "a",
}


def encode_gt3_ptbr(text: str) -> bytes:
    out = bytearray()
    for ch in text:
        if ch == "º":
            # EUC-JP ordinal/degree glyph used by Spanish Rank1st..12th (renders in HUD rank font)
            out.append(0xA1)
            out.append(0xEB)
        elif ch in GT3_VERIFIED_81:
            out.append(0x81)
            out.append(GT3_VERIFIED_81[ch])
        elif ch in SAFE_FALLBACK:
            out.append(ord(SAFE_FALLBACK[ch]))
        elif 0x20 <= ord(ch) <= 0x7E:
            out.append(ord(ch))
        else:
            out.append(ord("?"))
    return bytes(out)


# Complete PT-BR translation of all 194 entries in text/realtime.dat (MLTX)
REALTIME_PTBR = {
    "DATABASEPARTS_PTEXT_ASCC": "Sistema de Controle de Estabilidade",
    "DATABASEPARTS_PTEXT_BRAKE": "Freios",
    "DATABASEPARTS_PTEXT_BRAKE_CONTROLLER": "Controle de Balanço de Freio",
    "DATABASEPARTS_PTEXT_BRAKE_SP": "Freios Esportivos",
    "DATABASEPARTS_PTEXT_CLUTCH": "Embreagem",
    "DATABASEPARTS_PTEXT_CLUTCH_1": "Embreagem/Simples",
    "DATABASEPARTS_PTEXT_CLUTCH_2": "Embreagem/Dupla",
    "DATABASEPARTS_PTEXT_CLUTCH_3": "Embreagem/Tripla",
    "DATABASEPARTS_PTEXT_COMPUTER": "Chip de Corrida",
    "DATABASEPARTS_PTEXT_COMPUTER_NORMAL": "Normal",
    "DATABASEPARTS_PTEXT_COMPUTER_SPORTS": "Esporte",
    "DATABASEPARTS_PTEXT_CONTROL": "Simulação",
    "DATABASEPARTS_PTEXT_DISPLACEMENT": "Aumento de Cilindrada",
    "DATABASEPARTS_PTEXT_ENGINE_BALANCE": "Balanceamento de Motor",
    "DATABASEPARTS_PTEXT_EQUIP": "Equipado",
    "DATABASEPARTS_PTEXT_FLYWHEEL": "Volante Motor",
    "DATABASEPARTS_PTEXT_FLYWHEEL_1": "Volante/Esportivo",
    "DATABASEPARTS_PTEXT_FLYWHEEL_2": "Volante/Semi-Corrida",
    "DATABASEPARTS_PTEXT_FLYWHEEL_3": "Volante/Corrida",
    "DATABASEPARTS_PTEXT_GEAR": "Transmissão",
    "DATABASEPARTS_PTEXT_GEAR_1": "Transmissão/Esportiva",
    "DATABASEPARTS_PTEXT_GEAR_2": "Transmissão/Semi-Corrida",
    "DATABASEPARTS_PTEXT_GEAR_3": "Transmissão/Corrida Total",
    "DATABASEPARTS_PTEXT_INTERCOOLER": "Intercooler",
    "DATABASEPARTS_PTEXT_INTERCOOLER_1": "Intercooler/Esportivo",
    "DATABASEPARTS_PTEXT_INTERCOOLER_2": "Intercooler/Corrida",
    "DATABASEPARTS_PTEXT_LIGHT_WEIGHT": "Redução de Peso",
    "DATABASEPARTS_PTEXT_LIGHT_WEIGHT_1": "Peso Leve/Estágio 1",
    "DATABASEPARTS_PTEXT_LIGHT_WEIGHT_2": "Peso Leve/Estágio 2",
    "DATABASEPARTS_PTEXT_LIGHT_WEIGHT_3": "Peso Leve/Estágio 3",
    "DATABASEPARTS_PTEXT_LSD": "Diferencial LSD",
    "DATABASEPARTS_PTEXT_LSD_1": "LSD/1 Via",
    "DATABASEPARTS_PTEXT_LSD_2": "LSD/2 Vias",
    "DATABASEPARTS_PTEXT_LSD_3": "LSD/1.5 Via",
    "DATABASEPARTS_PTEXT_LSD_4": "LSD/Totalmente Ajustável",
    "DATABASEPARTS_PTEXT_LSD_5": "Controlador AYC",
    "DATABASEPARTS_PTEXT_MODIFY": "Instalado",
    "DATABASEPARTS_PTEXT_MUFFLER": "Escapamento",
    "DATABASEPARTS_PTEXT_MUFFLER_1": "Escape/Esportivo",
    "DATABASEPARTS_PTEXT_MUFFLER_2": "Escape/Semi-Corrida",
    "DATABASEPARTS_PTEXT_MUFFLER_3": "Escape/Corrida",
    "DATABASEPARTS_PTEXT_NA_TUNE": "Preparação Aspirada",
    "DATABASEPARTS_PTEXT_NA_TUNE_1": "Aspirado/Estágio 1",
    "DATABASEPARTS_PTEXT_NA_TUNE_2": "Aspirado/Estágio 2",
    "DATABASEPARTS_PTEXT_NA_TUNE_3": "Aspirado/Estágio 3",
    "DATABASEPARTS_PTEXT_NORMAL": "Normal",
    "DATABASEPARTS_PTEXT_NOTHING": "N/D",
    "DATABASEPARTS_PTEXT_NO_EQUIP": "-",
    "DATABASEPARTS_PTEXT_NO_MODIFY": "-",
    "DATABASEPARTS_PTEXT_PORTPOLISH": "Polimento de Dutos",
    "DATABASEPARTS_PTEXT_PROPELLERSHAFT": "Eixo Cardã",
    "DATABASEPARTS_PTEXT_PROPELLERSHAFT_1": "Eixo Cardã/Carbono",
    "DATABASEPARTS_PTEXT_RACING_MODIFY": "Modificação de Corrida",
    "DATABASEPARTS_PTEXT_STAGE_1": "Estágio 1",
    "DATABASEPARTS_PTEXT_STAGE_2": "Estágio 2",
    "DATABASEPARTS_PTEXT_STAGE_3": "Estágio 3",
    "DATABASEPARTS_PTEXT_STAGE_4": "Estágio 4",
    "DATABASEPARTS_PTEXT_SUSPENSION": "Suspensão",
    "DATABASEPARTS_PTEXT_SUSPENSION_1": "Suspensão Esportiva",
    "DATABASEPARTS_PTEXT_SUSPENSION_2": "Suspensão Semi-Corrida",
    "DATABASEPARTS_PTEXT_SUSPENSION_3": "Suspensão Total Ajustável",
    "DATABASEPARTS_PTEXT_TCSC": "Controle de Tração TCS",
    "DATABASEPARTS_PTEXT_TIRE": "Pneus",
    "DATABASEPARTS_PTEXT_TIRE_1": "Pneus Esportivos",
    "DATABASEPARTS_PTEXT_TIRE_2": "Pneus Slick de Corrida",
    "DATABASEPARTS_PTEXT_TIRE_3": "Pneus Corrida Médios",
    "DATABASEPARTS_PTEXT_TIRE_4": "Pneus Corrida Macios",
    "DATABASEPARTS_PTEXT_TIRE_5": "Pneus Corrida Supermacios",
    "DATABASEPARTS_PTEXT_TIRE_6": "Pneus Simulação",
    "DATABASEPARTS_PTEXT_TIRE_7": "Pneus de Terra/Rali",
    "DATABASEPARTS_PTEXT_TIRE_8": "Pneus de Chuva",
    "DATABASEPARTS_PTEXT_TIRE_CONTROL": "Pneus Simulação",
    "DATABASEPARTS_PTEXT_TIRE_DIRT": "Pneus de Terra/Rali",
    "DATABASEPARTS_PTEXT_TIRE_HARD": "Pneus Slick de Corrida",
    "DATABASEPARTS_PTEXT_TIRE_MEDIUM": "Pneus Corrida Médios",
    "DATABASEPARTS_PTEXT_TIRE_MEDIUM_HARD": "Pneus Corrida Médio-Duros",
    "DATABASEPARTS_PTEXT_TIRE_MEDIUM_SOFT": "Pneus Corrida Médio-Macios",
    "DATABASEPARTS_PTEXT_TIRE_NORMAL": "Pneus Normais",
    "DATABASEPARTS_PTEXT_TIRE_SOFT": "Pneus Corrida Macios",
    "DATABASEPARTS_PTEXT_TIRE_SPORTS": "Pneus Esportivos",
    "DATABASEPARTS_PTEXT_TIRE_SUPER_HARD": "Pneus Corrida Superduros",
    "DATABASEPARTS_PTEXT_TIRE_SUPER_SOFT": "Pneus Corrida Supermacios",
    "DATABASEPARTS_PTEXT_TURBINE_KIT": "Kit Turbo",
    "DATABASEPARTS_PTEXT_TURBINE_KIT_1": "Kit Turbo/Estágio 1",
    "DATABASEPARTS_PTEXT_TURBINE_KIT_2": "Kit Turbo/Estágio 2",
    "DATABASEPARTS_PTEXT_TURBINE_KIT_3": "Kit Turbo/Estágio 3",
    "DATABASEPARTS_PTEXT_TURBINE_KIT_4": "Kit Turbo/Estágio 4",
    "DATABASEPARTS_PTEXT_V_CT_DEF": "Diferencial Central Variável",
    "DATABASERACECATEGORY_TEXT_CATEGORY_2P_BATTLE": "Duelo 2J",
    "DATABASERACECATEGORY_TEXT_CATEGORY_ARCADE": "Corrida Arcade",
    "DATABASERACECATEGORY_TEXT_CATEGORY_FREE_TIME_TRIAL": "Treino Livre",
    "DATABASERACECATEGORY_TEXT_CATEGORY_GT_CHAMPIONSHIP": "Campeonato",
    "DATABASERACECATEGORY_TEXT_CATEGORY_GT_LICENSE_A": "Lic. A-",
    "DATABASERACECATEGORY_TEXT_CATEGORY_GT_LICENSE_B": "Lic. B-",
    "DATABASERACECATEGORY_TEXT_CATEGORY_GT_LICENSE_IA": "Lic. IA-",
    "DATABASERACECATEGORY_TEXT_CATEGORY_GT_LICENSE_IB": "Lic. IB-",
    "DATABASERACECATEGORY_TEXT_CATEGORY_GT_LICENSE_RALLY": "Lic. Rali-",
    "DATABASERACECATEGORY_TEXT_CATEGORY_GT_LICENSE_SUPER": "Lic. S-",
    "DATABASERACECATEGORY_TEXT_CATEGORY_GT_MACHINE_TEST_1000": "Teste 0-1000m",
    "DATABASERACECATEGORY_TEXT_CATEGORY_GT_MACHINE_TEST_400": "Teste 0-400m",
    "DATABASERACECATEGORY_TEXT_CATEGORY_GT_MACHINE_TEST_MAX": "Teste Vel. Máxima",
    "DATABASERACECATEGORY_TEXT_CATEGORY_LIMITED_TIME_TRIAL": "Contra o Tempo",
    "GTMODE_ALREADY_YOU_BOUGHT": "Comprado",
    "MEMORYCARDTEXT_Broken": "Arquivo Danif.",
    "MEMORYCARDTEXT_CPNo": "Não",
    "MEMORYCARDTEXT_CPYes": "Sim",
    "MEMORYCARDTEXT_CorruptFile": "Dados Corrompidos",
    "MEMORYCARDTEXT_KbFree": "KB Livres",
    "MEMORYCARDTEXT_Lap": "volta",
    "MEMORYCARDTEXT_Laps": "voltas",
    "MEMORYCARDTEXT_NO_MEMORYCARD": "Sem Memory Card (PS2)",
    "MEMORYCARDTEXT_Reading": "lendo...",
    "MEMORYCARDTEXT_Unformatted": "não formatado",
    "PRIZE_RT_MSG_BONUS_PREFIX": "Bonus",
    "RACEDISPLAY_AutoDrive": "PILOTO AUTOMÁTICO",
    "RACEDISPLAY_BestTimeLabel": "Melhor",
    "RACEDISPLAY_DemoMode": "Demonstração",
    "RACEDISPLAY_EnduranceFinal": "ÚLTIMA VOLTA!",
    "RACEDISPLAY_EnduranceLaps": "FALTAM %d VOLTAS",
    "RACEDISPLAY_ExamFail": "REPROVADO",
    "RACEDISPLAY_ExamPass": "APROVADO",
    "RACEDISPLAY_ExamTimeOver": "TEMPO ESGOTADO",
    "RACEDISPLAY_FastestTimeLabel": "Mais Rápida",
    "RACEDISPLAY_FreeRunHelp": "Aperte START para encerrar a sessão",
    "RACEDISPLAY_FreeRunReady": "Cronômetro inicia na linha de chegada",
    "RACEDISPLAY_GameOver": "FIM DE JOGO",
    "RACEDISPLAY_LapCountLabel": "Volta",
    "RACEDISPLAY_LapDiffInfo": "Voltas",
    "RACEDISPLAY_LapTimeLabel": "Volta",
    "RACEDISPLAY_LastTimeLabel": "Última",
    "RACEDISPLAY_LiveMode": "Ao Vivo",
    "RACEDISPLAY_MaxSpeed": "Vel. Máxima",
    "RACEDISPLAY_NewRecord": "Novo Recorde",
    "RACEDISPLAY_PPTimeLabel": "PP",
    "RACEDISPLAY_PitIn": "%s nos Boxes...",
    "RACEDISPLAY_PlayerWin": "JOGADOR %d VENCEU",
    "RACEDISPLAY_PleaseConnect": "Erro de Conexão",
    "RACEDISPLAY_PolePosition": "%s na Pole Position",
    "RACEDISPLAY_PrizeBronze": "BRONZE",
    "RACEDISPLAY_PrizeGold": "OURO",
    "RACEDISPLAY_PrizeSilver": "PRATA",
    "RACEDISPLAY_QualifyMode": "CLASSIFICAÇÃO",
    "RACEDISPLAY_Rank10th": "10º",
    "RACEDISPLAY_Rank11th": "11º",
    "RACEDISPLAY_Rank12th": "12º",
    "RACEDISPLAY_Rank1st": "1º",
    "RACEDISPLAY_Rank2nd": "2º",
    "RACEDISPLAY_Rank3rd": "3º",
    "RACEDISPLAY_Rank4th": "4º",
    "RACEDISPLAY_Rank5th": "5º",
    "RACEDISPLAY_Rank6th": "6º",
    "RACEDISPLAY_Rank7th": "7º",
    "RACEDISPLAY_Rank8th": "8º",
    "RACEDISPLAY_Rank9th": "9º",
    "RACEDISPLAY_ReadyQualify": "Classificação inicia após 1 volta de aquec.",
    "RACEDISPLAY_RecordEnd": "Replay salvo com sucesso",
    "RACEDISPLAY_RecordLapLabel": "Volta Recorde",
    "RACEDISPLAY_RecordSpeed": "VELOC. RECORDE",
    "RACEDISPLAY_RecordSpeedLabel": "Recorde",
    "RACEDISPLAY_RecordTime": "TEMPO RECORDE",
    "RACEDISPLAY_RecordTimeLabel": "Recorde",
    "RACEDISPLAY_ReplayMode": "REPLAY",
    "RACEDISPLAY_SessionSpeedLabel": "Melhor",
    "RACEDISPLAY_StartQualify": "Iniciar Classificação",
    "RACEDISPLAY_TimeLabel": "Tempo",
    "RACEDISPLAY_TimeLimit": "Tempo Limite",
    "RACEDISPLAY_TimeTrialFail": "REPROVADO",
    "RACEDISPLAY_TotalTimeLabel": "Total",
    "RACEDISPLAY_TrialTimeLabel": "Tempo",
    "RACEDISPLAY_WaitOther": "Aguardando outros jogadores...",
    "RACEDISPLAY_WrongWay": "CONTRAMÃO",
    "RACEMENUTEXT_Lap": "volta",
    "RACEMENUTEXT_Laps": "voltas",
    "RACEMENUTEXT_Pt": "pt",
    "RACEMENUTEXT_Pts": "pts",
    "RACEMENUTEXT_Running": "Ainda Correndo...",
    "RACEMSG_SessionBest": "MELHOR DA SESSÃO",
    "SETTING_CUSTOM": "PERSONALIZADO",
    "SETTING_UNIT_LAPS": "%d Volta(s)",
    "SETTING_UNIT_LEVEL": "Nível",
    "SHORTMENU_LAPS_PLURAL": "Voltas",
    "SHORTMENU_LAPS_SINGLE": "Volta",
    "SHORTMENU_POINT_PLURAL": "pts",
    "SHORTMENU_POINT_SINGLE": "pt",
    "SHORTMENU_SESSION_AFTER": "Corrida",
}

# In-place UI text translations for key menu/BR/*.pmb files
PMB_TRANSLATIONS = {
    "Please complete one of the levels": "Complete um dos níveis primeiro",
    "Please select settings for this car": "Selecione os ajustes deste carro",
    "You must wait until all competitors are finished": "Aguarde todos os competidores terminarem",
    "This is already bought": "Já foi comprado",
    "Cars eligible for entry": "Carros elegíveis",
    "No cars are excluded": "Sem restrições",
    "The purchase is complete": "Compra concluída",
    "Do you want to buy this?": "Deseja comprar isto?",
    "Do you want to get into the car now?": "Deseja entrar no carro agora?",
    "BACK": "VOLTAR",
    "Max Power": "Potência",
    "Max Torque": "Torque Máx",
    "Drive type": "Tração",
    "Engine type": "Motor",
    "Aspiration type": "Aspiração",
    "Power / Weight Ratio": "Relação Peso/Potência",
    "Torque / Weight Ratio": "Relação Peso/Torque",
    "Displacement": "Cilindrada",
    "Vehicle Weight": "Peso do Carro",
    "Height": "Altura",
    "Length": "Compr.",
    "Total Width": "Largura",
    "Wheel Base": "Entre-eixos",
    "Tread(Front)": "Bitola(Diant.)",
    "Tread(Rear)": "Bitola(Tr.)",
    "A Grade License needed to enter": "Requer Licença A para entrar",
    "B Grade License needed to enter": "Requer Licença B para entrar",
    "Rally License needed to enter": "Requer Licença Rali",
    "IA Grade License needed to enter": "Requer Licença IA para entrar",
    "IB Grade License needed to enter": "Requer Licença IB para entrar",
    "S Grade License needed to enter": "Requer Licença S para entrar",
    "N/A": "N/D",
    "Equipped": "Equipado",
    "Brake Balance Controller": "Balanço de Freio",
    "Brake Balance Controler": "Balanço de Freio",
    "Normal": "Normal",
    "Racing": "Corrida",
    "Brake Kit": "Kit Freios",
    "Sports": "Esporte",
    "Twin Plate": "Disco Duplo",
    "Triple Plate": "Disco Triplo",
    "Clutch": "Embreag",
    "Semi Racing": "Semi-Corr.",
    "Flywheel": "Volante",
    "1way": "1 Via",
    "1.5way": "1.5 Via",
    "2way": "2 Vias",
    "Full Customisation": "Total Ajustável",
    "Close Gearing": "Marchas Curtas",
    "Super Close Gearing": "Marchas Supercurtas",
    "Transmission": "Transmissão",
    "Driveshaft/Carbon": "Cardã/Carbono",
    "Driveshaft": "Eixo Cardã",
    "Air Filter": "Filtro de Ar",
    "Suspension Kit": "Kit Suspensão",
    "Exhaust and Air Filter": "Escape e Filtro Ar",
    "NA Tuning": "Aspirado",
    "Port Polish": "Polim. Duto",
    "Full-Engine Balancing": "Balanc. do Motor",
    "Disp. Increase": "Aum. Cilindr.",
    "Turbo Kit": "Kit Turbo",
    "Front Tyres": "Pneus Diant",
    "Rear Tyres": "Pneus Tras.",
    "AYC Controller": "Controle AYC",
    "Stage1": "Nivel 1",
    "Stage2": "Nivel 2",
    "Stage3": "Nivel 3",
    "Stage4": "Nivel 4",
    "The data is damaged": "Dados corrompidos",
    "Invalid version of data": "Versao invalida",
    "COMPLETE": "CONCLUÍDO",
    "READING GAME DATA": "LENDO DADOS DO JOGO",
    "Do not remove Memory Card (PS2)": "Não remova o Memory Card (PS2)",
    "Load Failed": "Falha Ler",
    "Autoloading data from Memory Card (PS2).": "Carregando dados do Memory Card (PS2).",
    "Demonstration": "Demonstração",
    "CANCEL": "CANCEL",
    "Memory Card (PS2) is unformatted. Format and save?": "Memory Card não formatado. Formatar e salvar?",
    "Do you wish to overwrite this?": "Deseja sobrescrever este dado?",
    "SAVE OK?": "SALVAR?",
    "COPY OK?": "COPIAR?",
    "DELETE OK?": "APAGAR?",
    "LOAD OK?": "CARREGAR?",
    "Save changed comment?": "Salvar comentário?",
    "The same file already exists": "Este arquivo já existe",
    "Format Memory Card (PS2) in MEMORY CARD slot 1 and copy": "Formatar Memory Card (PS2) no slot 1 e copiar",
    "Format Memory Card (PS2) in MEMORY CARD slot 2 and copy": "Formatar Memory Card (PS2) no slot 2 e copiar",
    "CHANGE COMM": "EDITAR COM.",
    "COPY": "COPIAR",
    "DELETE": "APAGAR",
    "LOAD": "CARREG.",
    "RECORDS": "RECORDE",
    "This is objective record": "Este é o recorde alvo",
    "You can't delete it": "Não pode apagar",
    "ENTRY CODE": "CÓD. ENTR.",
    "You have been awarded a new car! Check your Garage!": "Você ganhou um carro novo! Veja sua Garagem!",
    "100% Achieved": "100% Concluído",
    "50% Achieved": "50% Concluído",
    "75% Achieved": "75% Concluído",
    "Completed Time Trial Mode": "Modo Contra Tempo Completo",
    "Completed Arcade Easy Mode": "Arcade Fácil Completo",
    "Completed Arcade Hard Mode": "Arcade Difícil Completo",
    "Completed Arcade Normal Mode": "Arcade Normal Completo",
    "Completed Arcade Pro Mode": "Arcade Pro Completo",
    "Won complete Championship Mode": "Campeonato Completo Vencido",
    "Endurance Race Win": "Vitória Endurance",
    "You have completed the Amateur League": "Você completou a Liga Amadora",
    "You have completed the Beginner Mode": "Você completou a Liga Iniciante",
    "You have completed all GT Mode races": "Você completou todas corridas GT",
    "You have completed all Rally Events": "Você completou todos os Ralis",
    "You have completed all Endurance Events.": "Você completou todas as Endurance.",
    "You have completed the Professional League": "Você completou a Liga Profissional",
    "A Licences: All Gold Grade": "Licença A: Tudo Ouro",
    "B Licences: All Gold Grade": "Licença B: Tudo Ouro",
    "AI Licenses: All Gold Grade": "Licença IA: Tudo Ouro",
    "IB Licenses: All Gold Grade": "Licença IB: Tudo Ouro",
    "Rally Licenses: All Gold Grade": "Licença Rali: Tudo Ouro",
    "S Licenses: All Gold Grade": "Licença S: Tudo Ouro",
    "Completed Solo Event": "Evento Solo Completo",
    # option1.pmb
    "Set to Default": "Padrão",
    "OFF": "NAO",
    "ON": "SIM",
    "Next": "Prox.",
    "END": "FIM",
    "Fully depress right pedal": "Pise fundo no pedal direito",
    "Fully depress left pedal": "Pise fundo no pedal esq.",
    "Position wheel dead centre": "Centralize o volante",
    "Turn wheel fully from left to right": "Gire o volante de um lado ao outro",
    "BEGINNER": "INICIANTE",
    "AMATEUR": "AMADOR",
    "PROFESSIONAL": "PROFISSIONAL",
    "SIMULATION": "SIMULAÇÃO",
    "GT FORCE CALIBRATION": "CALIBRAÇÃO GT FORCE",
    "GT FORCE BUTTON CONFIGURATION": "CONFIG. BOTÕES GT FORCE",
    "DEFAULT": "PADRÃO",
    "PLEASE CONNECT GT FORCE USB connector": "CONECTE o cabo USB do volante GT FORCE",
    "If Playstation2 vertical, use left port": "Se PS2 na vertical, use a porta esq.",
    "If Playstation2 vertical, use right port": "Se PS2 na vertical, use a porta dir.",
    "Shuffle": "Aleat.",
    "Straight": "Em Ordem",
    "MANUAL": "MANUAL",
    "Strong": "Forte",
    "Light": "Leve",
    # gt_mode2.pmb (Home / Garagem)
    "Bought!": "Compr!",
    "Distance driven": "Distância",
    "Sort the cars by pressing the START button": "Ordene os carros apertando START",
    "ASP.": "ASP.",
    "DIST.": "DIST.",
    "DRIVE": "TRAÇ.",
    "MAKER": "MARCA",
    "POWER": "POT.",
    "PRICE": "PREÇO",
    "Do you want to sell this car?": "Deseja vender este carro?",
    "Sold!": "Vend!",
    "Item(s) fitted": "Peça(s) equip.",
    "back": "voltar",
    # gt_mode201.pmb (Loja de Peças / Tune Shop)
    "Purchased": "Comprado",
    "You Have All Tyres": "Já tem todos pneus",
    "You cannot install this in your current car.": "Não pode instalar no seu carro atual.",
    "SUSPENSION/SPORTS KIT": "SUSPENSÃO/KIT ESPORTE",
    "SUSPENSION/SEMI-RACING": "SUSPENSÃO/SEMI-CORRIDA",
    "SUSPENSION/FULLY CUSTOMISED SERVICE": "SUSPENSÃO/TOTALMENTE AJUSTÁVEL",
    "Sports Brakes": "Freios Esporte",
    "Purchase is complete.": "Compra concluída.",
    "Do you want to buy this part?": "Deseja comprar esta peça?",
    "Will you proceed?": "Deseja continuar?",
    "All Racing Tyres": "Todos Pneus Corrida",
    "Clutch/Single": "Embreag/Simples",
    "Clutch/Twin": "Embreag/2D",
    "Clutch/Triple": "Embreag/Tripla",
    "Flywheel/Sports": "Volante/Esporte",
    "Flywheel/Semi-Racing": "Volante/Semi-Corrida",
    "Flywheel/Racing": "Volante/Corrida",
    "Transmission/Sports": "Câmbio/Esportivo",
    "Transmission/Semi-Racing": "Câmbio/Semi-Corrida",
    "Transmission/Full-Racing": "Câmbio/Corrida Total",
    "LSD/1 WAY": "LSD/1 VIA",
    "LSD/1.5 WAY": "LSD/1.5 VIA",
    "LSD/2 WAY": "LSD/2 VIAS",
    "LSD/FULL CUSTOMISATION": "LSD/TOTAL AJUSTÁVEL",
    "EXHAUST AND AIR CLEANER/SPORTS": "ESCAPE E FILTRO DE AR/ESPORTE",
    "EXHAUST AND AIR CLEANER/SEMI-RACING": "ESCAPE E FILTRO DE AR/SEMI-CORRIDA",
    "EXHAUST AND AIR CLEANER/RACING": "ESCAPE E FILTRO DE AR/CORRIDA",
    "NA TUNING/STAGE 1": "ASPIRADO/ESTÁGIO 1",
    "NA TUNING/STAGE 2": "ASPIRADO/ESTÁGIO 2",
    "NA TUNING/STAGE 3": "ASPIRADO/ESTÁGIO 3",
    # gt_mode401.pmb (Licenças)
    "Information": "Informação",
    "Race cornering 1": "Curvas de corrida 1",
    "Race cornering 2": "Curvas de corrida 2",
    "Race cornering 3": "Curvas de corrida 3",
    "Circular turning 1": "Curva circular 1",
    "Circular turning 2": "Curva circular 2",
    "Taking long corners": "Curvas longas",
    "Taking blind corners": "Curvas cegas",
    "Domestic Class A license final exam": "Exame final da Licença Nacional A",
    "Starting, accelerating and stopping 1": "Largada, aceleração e frenagem 1",
    "Starting, accelerating and stopping 2": "Largada, aceleração e frenagem 2",
    "Basics of cornering 1: FF cars": "Básico de curvas 1: carros FF",
    "Basics of cornering 2: FR cars": "Básico de curvas 2: carros FR",
    "Cornering response 1: FF cars": "Resposta em curva 1: carros FF",
    "Cornering response 2:FR cars": "Resposta em curva 2: carros FR",
    "Basics of sequential cornering": "Básico de curvas em sequência",
    "Domestic Class B License final exam": "Exame final da Licença Nacional B",
    "Basics of rally course driving 1": "Básico de pilotagem em rali 1",
    "Basics of rally course driving 2": "Básico de pilotagem em rali 2",
    "Basics of rally course driving 3": "Básico de pilotagem em rali 3",
    "Rally race driving 1": "Corrida de rali 1",
    "Rally race driving 2": "Corrida de rali 2",
    "Drift lesson 1": "Aula Drift 1",
    "Drift lesson 2": "Aula Drift 2",
    "Rally license final exam": "Exame final Licença Rali",
    "High speed sequential corners 1": "Curvas rápidas em sequência 1",
    "High speed sequential corners 2": "Curvas rápidas em sequência 2",
    "High speed sequential corners 3": "Curvas rápidas em sequência 3",
    "Cornering from limit braking 3": "Curva com frenagem limite 3",
    "Corkscrews": "Saca-rolha",
    # qm_*.pmb & pause1.pmb (Menus Rápidos / Pós-corrida / Pausa)
    "Race Results": "Resultados",
    "Restart": "Reinic.",
    "Exit from this event": "Sair deste evento",
    "Begin the Replay": "Iniciar o Replay",
    "Save replay": "Salv.Replay",
    "Records": "Recorde",
    "Options Menu": "Menu de Opções",
    "Free Run": "Treino Lvr.",
    "Begin Free Run": "Iniciar Treino",
    "Save Best Lap replay": "Salvar Melhor Volta",
    "Load Settings": "Carregar Ajuste",
    "Save Settings": "Salvar Ajustes",
    "Change your car engine settings": "Alterar os ajustes do carro",
    "Load Ghost Data": "Carregar Ghost",
    "View the Data Logger": "Ver Analisador de Dados",
    "Time Attack Menu": "Menu Contra o Tempo",
    "Begin the Time Trial": "Iniciar Contra o Tempo",
    "Circuit Demonstration": "Demonstração da Pista",
    "RACE MENU": "MENU CORR.",
    "Begin the Race": "Iniciar Corrida",
    "Qualify to improve your starting position": "Classifique para melhorar sua posição",
    "Are you sure you wish to quit the championship?": "Tem certeza que deseja sair do campeonato?",
    "Championship Menu": "Menu Campeonato",
    "Race will be stopped": "A corrida será parada",
    "Move to next session": "Ir para próxima etapa",
    "Save Game": "Salvar Jogo",
    "Start the License Test": "Iniciar Teste Licença",
    "ARE YOU SURE?": "TEM CERTEZA?",
    # gt_mode502..506.pmb (Eventos / Campeonatos)
    "You cannot take part in this event yet": "Você ainda não pode participar disto",
    "Sunday Cup": "Copa Dom.",
    "Japanese Car Championship": "Campeonato Japonês",
    "Stars and Stripes Competition": "Copa Estrelas e Listras",
    "Rally Challenge": "Desafio de Rali",
}


def find_vol_files():
    with open(VOL_PATH, "rb") as f:
        vol_toc = f.read(0x1AABF)

    def get_str(off):
        p = off & 0xFFFFFF
        end = vol_toc.index(b"\xff", p)
        return bytes(b ^ 0xFF for b in vol_toc[p:end]).decode("ascii", "ignore")

    files = {}

    def walk(off, prefix=""):
        cnt = struct.unpack_from("<I", vol_toc, off + 4)[0]
        for i in range(cnt):
            c = struct.unpack_from("<I", vol_toc, off + 8 + i * 4)[0]
            if c == 0 or c == off:
                continue
            h = struct.unpack_from("<I", vol_toc, c)[0]
            fl = h >> 24
            name = get_str(h & 0xFFFFFF)
            if name in (".", "..") or (prefix and name == prefix.split("/")[-2]):
                continue
            path = f"{prefix}{name}"
            if fl == 1:
                if path in ("text", "menu", "menu/BR"):
                    walk(c, path + "/")
            elif fl == 0:
                sec, sz = struct.unpack_from("<II", vol_toc, c + 4)
                files[path] = (sec, sz)

    walk(0x14)
    return files


def patch_realtime_dat(vol_files, manifest_lines):
    sec, sz = vol_files["text/realtime.dat"]
    with open(VOL_PATH, "rb") as f:
        f.seek(sec * 2048)
        d = bytearray(f.read(sz))

    magic, ver, off_str, count, lang_stride = struct.unpack_from("<4sIIII", d, 0)
    assert magic == b"MLTX"
    patched = 0
    truncated = 0

    for i in range(count):
        k_off, v_off = struct.unpack_from("<II", d, 0x14 + i * 8)
        k_end = d.index(b"\x00", k_off)
        key = d[k_off:k_end].decode("ascii", "ignore")
        if key not in REALTIME_PTBR:
            continue
        if i + 1 < count:
            _, next_v_off = struct.unpack_from("<II", d, 0x14 + (i + 1) * 8)
            slot_size = next_v_off - v_off
        else:
            slot_size = lang_stride - v_off

        enc = encode_gt3_ptbr(REALTIME_PTBR[key])
        if len(enc) >= slot_size:
            # Trim safely without splitting a 0x81 XX 2-byte sequence
            limit = slot_size - 1
            cut = bytearray()
            idx = 0
            while idx < len(enc):
                step = 2 if enc[idx] == 0x81 else 1
                if len(cut) + step > limit:
                    break
                cut.extend(enc[idx : idx + step])
                idx += step
            enc = bytes(cut)
            truncated += 1
            print(f"  [WARN] truncated {key} to {len(enc)}/{slot_size-1}B: {REALTIME_PTBR[key]!r}")

        # Patch both L1 (US English) and L2 (BR British English)
        for lang in (1, 2):
            p = off_str + lang * lang_stride + v_off
            d[p : p + len(enc)] = enc
            d[p + len(enc) : p + slot_size] = b"\x00" * (slot_size - len(enc))
        patched += 1

    out_path = OVERLAY_DIR / "realtime.dat"
    out_path.write_bytes(d)
    iso_lba = GT3_VOL_ISO_LBA + sec
    manifest_lines.append(f"0x{iso_lba:x} realtime.dat")
    print(f"[OK] text/realtime.dat: {patched}/{count} strings translated (truncated={truncated}) -> ISO LBA 0x{iso_lba:x}")


def patch_pmb_files(vol_files, manifest_lines):
    targets = [
        "menu/BR/arcade1.pmb",
        "menu/BR/gt_mode1.pmb",
        "menu/BR/gt_mode2.pmb",
        "menu/BR/gt_mode201.pmb",
        "menu/BR/gt_mode401.pmb",
        "menu/BR/gt_mode502.pmb",
        "menu/BR/gt_mode503.pmb",
        "menu/BR/gt_mode504.pmb",
        "menu/BR/gt_mode505.pmb",
        "menu/BR/gt_mode506.pmb",
        "menu/BR/option1.pmb",
        "menu/BR/setting1.pmb",
        "menu/BR/memorycard1.pmb",
        "menu/BR/records1.pmb",
        "menu/BR/car_get1.pmb",
        "menu/BR/pause1.pmb",
        "menu/BR/qm_arc_result1.pmb",
        "menu/BR/qm_arc_tt_free1.pmb",
        "menu/BR/qm_arc_tt_ltd1.pmb",
        "menu/BR/qm_gt_event1.pmb",
        "menu/BR/qm_gt_event_champ1.pmb",
        "menu/BR/qm_gt_result1.pmb",
        "menu/BR/qm_gt_result_champ1.pmb",
        "menu/BR/qm_gt_license1.pmb",
    ]
    total_repl = 0
    with open(VOL_PATH, "rb") as f:
        for rel in targets:
            if rel not in vol_files:
                continue
            sec, sz = vol_files[rel]
            f.seek(sec * 2048)
            d = bytearray(f.read(sz))
            _, _, _, img_off = struct.unpack_from("<4I", d, 0)
            meta_end = min(img_off, sz)
            repl_in_file = 0

            # Replace exact widget strings followed by null padding + font name (sw_...)
            for en, pt in PMB_TRANSLATIONS.items():
                en_b = en.encode("latin1")
                enc_pt = encode_gt3_ptbr(pt)
                pos = 0
                while True:
                    idx = d.find(en_b + b"\x00", pos, meta_end)
                    if idx == -1:
                        break
                    # Check exact slot length up to next non-zero byte (font name / next field)
                    end_null = idx + len(en_b)
                    while end_null < meta_end and d[end_null] == 0:
                        end_null += 1
                    slot_len = end_null - idx
                    # Only replace if preceded by null/non-ASCII (exact string start) and fits cleanly
                    if idx > 0 and 0x20 <= d[idx - 1] <= 0x7E:
                        pos = idx + 1
                        continue
                    if len(enc_pt) < slot_len:
                        d[idx : idx + len(enc_pt)] = enc_pt
                        d[idx + len(enc_pt) : end_null] = b"\x00" * (slot_len - len(enc_pt))
                        repl_in_file += 1
                    else:
                        print(f"  [SKIP] {rel}: {en!r} -> {pt!r} ({len(enc_pt)}B >= slot {slot_len}B)")
                    pos = end_null

            if repl_in_file > 0:
                fname = Path(rel).name
                (OVERLAY_DIR / fname).write_bytes(d)
                iso_lba = GT3_VOL_ISO_LBA + sec
                manifest_lines.append(f"0x{iso_lba:x} {fname}")
                total_repl += repl_in_file
                print(f"[OK] {rel}: {repl_in_file} strings patched -> ISO LBA 0x{iso_lba:x}")
    print(f"[OK] Total PMB strings patched: {total_repl}")


def main():
    OVERLAY_DIR.mkdir(parents=True, exist_ok=True)
    vol_files = find_vol_files()
    manifest_lines = [
        "# GT3 PAL v1.00 PT-BR ISO Sector Overlay Manifest",
        "# Format: <iso_lba_hex> <filename>",
    ]
    patch_realtime_dat(vol_files, manifest_lines)
    patch_pmb_files(vol_files, manifest_lines)
    (OVERLAY_DIR / "manifest.txt").write_text("\n".join(manifest_lines) + "\n", encoding="utf-8")
    print(f"[OK] Manifest saved to {OVERLAY_DIR / 'manifest.txt'}")


if __name__ == "__main__":
    main()
