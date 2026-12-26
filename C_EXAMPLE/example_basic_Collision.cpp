/**
 * @file example_basic_Collision.cpp
 * @brief Example demonstrating dual-arm PD-mode motion (STATE_PD) planned by
 *        the SDK MoveJ planner (FX_L1_Kinematics_PlanJointMove) with SDK-level
 *        joint collision detection (collided arm reverts to the position from
 *        FX_COLLISION_REVERT_TIME_MS ago before E-Stop; the other arm E-Stops
 *        immediately).
 *
 * This example shows how to:
 * - Query SDK and controller versions
 * - Recover ARM0 / ARM1 from ERROR state and switch to IDLE
 * - Initialize dual-arm kinematics from controller ini config
 * - Switch both arms into PD control mode (STATE_PD)
 * - Plan and execute smooth MoveJ trajectories via FX_L1_Kinematics_PlanJointMove
 * - Configure joint collision thresholds (FX_L1_Runtime_SetCollisionValve) and
 *   enable collision detection (FX_L1_Runtime_EnableCollision)
 * - Monitor collision bitmask via FX_L1_Runtime_GetCollisionState
 * - Reset error (clearing collision_state) and return both arms to STATE_IDLE
 *
 * @warning Ensure the workspace around pos1 and pos2 is clear before running this example.
 */

#include "L1Robot.h"
#include <math.h>
#include <string.h>

#ifdef _WIN32
#define SLEEP_MS(ms) Sleep(ms)
#else
#define SLEEP_MS(ms) usleep((ms) * 1000)
#endif

/**
 * @brief Convert FXStateType enumeration to human-readable string.
 */
static const char* StateType2Str(FXStateType state_type)
{
    switch (state_type)
    {
        case FX_STATE_IDLE:         return "STATE_IDLE";
        case FX_STATE_POSITION:     return "STATE_POSITION";
        case FX_STATE_IMP_JOINT:    return "STATE_IMP_JOINT";
        case FX_STATE_IMP_CART:     return "STATE_IMP_CART";
        case FX_STATE_IMP_FORCE:    return "STATE_IMP_FORCE";
        case FX_STATE_DRAG_JOINT:   return "STATE_DRAG_JOINT";
        case FX_STATE_DRAG_CART_X:  return "STATE_DRAG_CART_X";
        case FX_STATE_DRAG_CART_Y:  return "STATE_DRAG_CART_Y";
        case FX_STATE_DRAG_CART_Z:  return "STATE_DRAG_CART_Z";
        case FX_STATE_DRAG_CART_R:  return "STATE_DRAG_CART_R";
        case FX_STATE_RELEASE:      return "STATE_RELEASE";
        case FX_STATE_PD:           return "STATE_PD";
        case FX_STATE_ERROR:        return "STATE_ERROR";
        case FX_STATE_TRANSFERRING: return "STATE_TRANSFERRING";
        case FX_STATE_UNKNOWN:
        default:                    return "STATE_UNKNOWN";
    }
}

static int PollAnyCollision(int enabled[2], int col_mask[2])
{
    int hit = 0;
    const FXObjType objs[2] = { FX_OBJ_ARM0, FX_OBJ_ARM1 };
    for (int id = 0; id < 2; id++)
    {
        int en = 0;
        int mask = 0;
        if (FX_L1_Runtime_GetCollisionState(objs[id], &en, &mask) == FUNC_RET_SUCCESS)
        {
            enabled[id]  = en;
            col_mask[id] = mask;
            if (mask != 0) hit = 1;
        }
    }
    return hit;
}

/**
 * @brief Plan dual-arm MoveJ trajectories with SDK planner and stream to STATE_PD at 100 Hz.
 *
 * @return 0 on arrival, 1 if collision triggered, -1 on error.
 */
static int MoveDualArmPlannedPD(FX_MotionHandle kine_handle,
                                double targets[2][7],
                                double vel_ratio,
                                double acc_ratio,
                                int check_collision,
                                const char* tag,
                                int enabled[2],
                                int col_mask[2])
{
    static double planned_points[2][FX_MOTION_MAX_POINT_NUM * 7];
    int point_num[2] = { 0, 0 };

    const ROBOT_RT* rt_ptr = FX_L1_Fbk_GetRT();
    const FXObjType objs[2] = { FX_OBJ_ARM0, FX_OBJ_ARM1 };
    const int plan_freq = 100; /* 100 Hz = 10 ms per PD step */

    double plan_v = vel_ratio / 100.0;
    double plan_a = acc_ratio / 100.0;
    if (plan_v < 0.05) plan_v = 0.05;
    if (plan_v > 1.0)  plan_v = 1.0;
    if (plan_a < 0.05) plan_a = 0.05;
    if (plan_a > 1.0)  plan_a = 1.0;

    for (int id = 0; id < 2; id++)
    {
        double start_deg[7];
        double max_dist = 0.0;
        for (int j = 0; j < 7; j++)
        {
            start_deg[j] = (double)rt_ptr->m_ARMS[id].m_ARM_OUT.m_ARM_FBK_Joint_Pos[j];
            double d = fabs(targets[id][j] - start_deg[j]);
            if (d > max_dist) max_dist = d;
        }

        if (max_dist < 0.5)
        {
            memcpy(&planned_points[id][0], targets[id], sizeof(double) * 7);
            point_num[id] = 1;
            continue;
        }

        int ret = FX_L1_Kinematics_PlanJointMove(kine_handle, id,
                                                 start_deg, targets[id],
                                                 plan_v, plan_a, plan_freq,
                                                 planned_points[id], &point_num[id]);
        if (ret != FUNC_RET_SUCCESS || point_num[id] <= 0)
        {
            printf("[ERROR] PlanJointMove Arm%d failed on %s (ret=%d, pts=%d)\n",
                   id, tag, ret, point_num[id]);
            return -1;
        }
        printf("[PLAN] %s Arm%d -> {%.1lf, %.1lf, %.1lf, %.1lf, %.1lf, %.1lf, %.1lf} (pts=%d, col=%s)\n",
               tag, id,
               targets[id][0], targets[id][1], targets[id][2], targets[id][3],
               targets[id][4], targets[id][5], targets[id][6],
               point_num[id], check_collision ? "ON" : "OFF");
    }

    int max_steps = (point_num[0] > point_num[1]) ? point_num[0] : point_num[1];
    for (int step = 0; step < max_steps; step++)
    {
        if (check_collision && PollAnyCollision(enabled, col_mask))
        {
            return 1;
        }

        for (int id = 0; id < 2; id++)
        {
            int idx = (step < point_num[id]) ? step : (point_num[id] - 1);
            double cmd[7];
            memcpy(cmd, &planned_points[id][idx * 7], sizeof(cmd));

            if (FX_L1_Fbk_CurrentState(objs[id]) == FX_STATE_ERROR ||
                FX_L1_Runtime_SetJointPosPDCmd((unsigned int)(1 + id), objs[id], cmd) != FUNC_RET_SUCCESS)
            {
                if (check_collision && PollAnyCollision(enabled, col_mask))
                {
                    return 1;
                }
                printf("[WARN] Arm%d aborted on %s (step=%d)\n", id, tag, step);
                return -1;
            }
        }
        SLEEP_MS(10);
    }

    SLEEP_MS(100);
    return 0;
}

/**
 * @brief Entry point of the SDK-planned PD collision detection example.
 *
 * Workflow overview:
 * 1. Initialize communication with the robot controller and query versions
 * 2. Check and recover ARM0 / ARM1 state (ERROR -> IDLE)
 * 3. Create kinematics context and load ARM0 / ARM1 parameters from controller ini
 * 4. Switch both arms into PD control mode (STATE_PD)
 * 5. Move both arms to pos1 with collision detection disabled
 * 6. Set joint collision thresholds and enable collision detection
 * 7. Reciprocate between pos1 and pos2 using SDK PlanJointMove while monitoring collision
 * 8. On collision or completion, reset error / switch both arms to STATE_IDLE
 *
 * @param[in] argc Argument count (unused)
 * @param[in] argv Argument vector (unused)
 * @return int Exit code (0 on normal exit)
 */
int main(int argc, char** argv)
{
    int sdk_version = 0;                  ///< SDK version number
    int controller_version = 0;           ///< Controller firmware version
    unsigned int system_errorcode = 0;    ///< Last system error code
    FX_MotionHandle kine_handle = 0;      ///< SDK kinematics/planner context
    const FXObjType objs[2] = { FX_OBJ_ARM0, FX_OBJ_ARM1 };

    /* =================== User-Configurable Parameters =================== */
    double vel_ratio = 30.0;              ///< Motion velocity ratio (%)
    double acc_ratio = 30.0;              ///< Motion acceleration ratio (%)
    int    cycles    = 3;                 ///< Reciprocating cycles (0 = infinite until collision)
    int    pd_cycle_time = 0;             ///< PD command cycle time (ms)

    /* PD stiffness and damping coefficients */
    double k_run[7] = { 10.0, 10.0, 10.0, 8.0, 4.0, 4.0, 4.0 };
    double d_run[7] = { 0.3,  0.3,  0.3,  0.3, 0.3, 0.3, 0.3 };

    /* Joint collision detection thresholds (Nm); optional, SDK has built-in defaults */
    double thr_lp[7] = { 10.540662, 18.500000, 4.072528, 8.500000, 0.567422, 0.700000, 0.471212 };
    double thr_hp[7] = { 10.233912, 21.067787, 6.222455, 8.170912, 0.466552, 0.583832, 0.494975 };

    /* Dual-arm target joint positions (deg): [0]=Arm0 (left), [1]=Arm1 (right, J1/J3/J5/J7 mirrored) */
    double pos1[2][7] = {
        { 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0 },
        { 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0 }
    };
    double pos2[2][7] = {
        {  90.0, -90.0, -90.0, -90.0, 0.0, 0.0, 0.0 },
        { -90.0, -90.0,  90.0, -90.0, 0.0, 0.0, 0.0 }
    };
    /* ==================================================================== */

    int enabled[2]  = { 0, 0 };
    int col_mask[2] = { 0, 0 };
    int move_ret    = 0;
    int triggered   = 0;
    int cycle       = 0;

    /* Get SDK version */
    sdk_version = FX_L1_System_GetSDKVersion();
    printf("SDK version is 0x%08x\n", sdk_version);

    /* Establish communication with the controller */
    if (FX_L1_System_Link(6, 6, 7, 190, FX_LOG_ALL_FLAG) < 0)
    {
        printf("Failed to link system\n");
        goto WAIT_EXIT;
    }

    /* Get controller version */
    controller_version = FX_L1_System_GetControllerVersion();
    printf("Controller version is 0x%08x\n", controller_version);

    /* Check and recover both arms to STATE_IDLE */
    for (int id = 0; id < 2; id++)
    {
        FXStateType st = FX_L1_Fbk_CurrentState(objs[id]);
        if (st == FX_STATE_ERROR)
        {
            printf("Arm%d is in STATE_ERROR, resetting error...\n", id);
            if (FX_L1_State_ResetError(objs[id], 2000, &system_errorcode) != FUNC_RET_SUCCESS)
            {
                printf("Failed to reset Arm%d error, errorcode = 0x%08x\n", id, system_errorcode);
                goto WAIT_EXIT;
            }
        }
        else if (st != FX_STATE_IDLE)
        {
            if (FX_L1_State_SwitchToIdle(objs[id], 2000) != FUNC_RET_SUCCESS)
            {
                printf("Failed to switch Arm%d to STATE_IDLE\n", id);
                goto WAIT_EXIT;
            }
        }
        FX_L1_Runtime_DisableCollision(objs[id]);
    }

    /* Initialize SDK kinematics/planner context from controller ini */
    kine_handle = FX_L1_Kinematics_Create();
    if (!kine_handle)
    {
        printf("Failed to create kinematics context\n");
        goto WAIT_EXIT;
    }
    for (int id = 0; id < 2; id++)
    {
        if (FX_L1_Kinematics_InitSingleArm_ByIniConfig(kine_handle, id) != FUNC_RET_SUCCESS)
        {
            printf("Failed to initialize Arm%d kinematics from ini config\n", id);
            goto WAIT_EXIT;
        }
    }

    /* Configure PD cycle time and switch both arms to STATE_PD */
    if (FX_L1_Config_SetPDCmdCycleTime(pd_cycle_time) != FUNC_RET_SUCCESS)
    {
        printf("Failed to set PD command cycle time\n");
        goto WAIT_EXIT;
    }

    printf("Both arms are in STATE_IDLE, press any key to transfer to STATE_PD and move to pos1\n");
    getchar();
    for (int id = 0; id < 2; id++)
    {
        if (FX_L1_State_SwitchToPDMode(objs[id], 5000, vel_ratio, acc_ratio, k_run, d_run) != FUNC_RET_SUCCESS)
        {
            printf("Failed to switch Arm%d to STATE_PD\n", id);
            goto SWITCH_IDLE;
        }
        SLEEP_MS(200);
    }

    /* Move both arms to pos1 with collision detection disabled */
    move_ret = MoveDualArmPlannedPD(kine_handle, pos1, 25.0, 25.0, 0, "INIT_POS1", enabled, col_mask);
    if (move_ret != 0)
    {
        printf("Failed to reach pos1\n");
        goto SWITCH_IDLE;
    }

    /* Configure collision thresholds and enable collision detection */
    for (int id = 0; id < 2; id++)
    {
        if (FX_L1_Runtime_SetCollisionValve(objs[id], thr_lp, thr_hp) != FUNC_RET_SUCCESS ||
            FX_L1_Runtime_EnableCollision(objs[id]) != FUNC_RET_SUCCESS)
        {
            printf("Failed to configure/enable collision detection on Arm%d\n", id);
            goto SWITCH_IDLE;
        }
    }
    SLEEP_MS(100);

    printf("Collision detection enabled, press any key to start SDK-planned reciprocating motion (%d cycles)\n",
           cycles);
    getchar();

    while (cycles == 0 || cycle < cycles)
    {
        char tag_b[32], tag_a[32];
        cycle++;
        snprintf(tag_b, sizeof(tag_b), "TO_POS2#%d", cycle);
        snprintf(tag_a, sizeof(tag_a), "TO_POS1#%d", cycle);

        move_ret = MoveDualArmPlannedPD(kine_handle, pos2, vel_ratio, acc_ratio, 1, tag_b, enabled, col_mask);
        if (move_ret == 1) { triggered = 1; break; }
        if (move_ret != 0) { break; }

        move_ret = MoveDualArmPlannedPD(kine_handle, pos1, vel_ratio, acc_ratio, 1, tag_a, enabled, col_mask);
        if (move_ret == 1) { triggered = 1; break; }
        if (move_ret != 0) { break; }
    }

    if (triggered)
    {
        /* Wait for PD revert window (FX_COLLISION_REVERT_TIME_MS) + E-Stop margin */
        SLEEP_MS(FX_COLLISION_REVERT_TIME_MS + 500);
        PollAnyCollision(enabled, col_mask);
        printf("\n==================== [COLLISION TRIGGERED] ====================\n");
        for (int id = 0; id < 2; id++)
        {
            FXStateType cur_st = FX_L1_Fbk_CurrentState(objs[id]);
            printf("Arm%d | enabled=%d | col_mask=0x%02x | joints: ", id, enabled[id], col_mask[id]);
            if (col_mask[id] == 0)
            {
                printf("NONE ");
            }
            else
            {
                for (int j = 0; j < 7; j++)
                {
                    if ((col_mask[id] >> j) & 1) printf("J%d ", j + 1);
                }
            }
            printf("| state=%s (%d)\n", StateType2Str(cur_st), (int)cur_st);
        }
        printf("===============================================================\n");
        printf("Press any key to reset error and transfer both arms to STATE_IDLE\n");
        getchar();
    }
    else if (move_ret == 0)
    {
        printf("\n[PASS] Finished %d cycles with 0 collisions. Press any key to transfer to STATE_IDLE\n", cycles);
        getchar();
    }

SWITCH_IDLE:
    for (int id = 0; id < 2; id++)
    {
        FX_L1_Runtime_DisableCollision(objs[id]);
        if (FX_L1_Fbk_CurrentState(objs[id]) == FX_STATE_ERROR)
        {
            if (FX_L1_State_ResetError(objs[id], 2000, &system_errorcode) != FUNC_RET_SUCCESS)
            {
                printf("Failed to reset Arm%d error, errorcode = 0x%08x\n", id, system_errorcode);
            }
        }
        else if (FX_L1_Fbk_CurrentState(objs[id]) != FX_STATE_IDLE)
        {
            FX_L1_State_SwitchToIdle(objs[id], 2000);
        }
        FX_L1_Runtime_GetCollisionState(objs[id], &enabled[id], &col_mask[id]);
        printf("Arm%d final state=%s, col_mask=0x%02x\n",
               id, StateType2Str(FX_L1_Fbk_CurrentState(objs[id])), col_mask[id]);
    }

WAIT_EXIT:
    if (kine_handle)
    {
        FX_L1_Kinematics_Destroy(kine_handle);
    }
    FX_L1_System_Unlink();
    printf("Press any key to exit\n");
    getchar();
    return 0;
}
